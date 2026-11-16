// SPDX-License-Identifier: GPL-3.0-or-later
// The exact alpha test of a candidate hit (vk_rt_alphax.cpp, shaders/rt_alpha.glsl's rt_alpha_exact; docs/ray-tracing.md, Cut-outs without micromaps): the parts that are
// arithmetic. Nothing of Vulkan here, so that tests/test_rt_alphax.cpp can run it on its own.
//
// What it is. A cut-out's baked bits (rt_hit_math.h) say, per micro-triangle, whether the game's texture is opaque at its centre. A ray that meets a triangle in a cell
// whose bit is clear passes it, with no fetch. In a cell whose bit is set the ray looks at the texture itself, as an any-hit shader would: the triangle's three texture
// coordinates (the game's own vertex and index memory, by device address: the record below), interpolated with the candidate's barycentrics, through the coordinate's
// matrix, and the alpha of the texture there (the bindless table of vk_rt_bindless.h) against the same threshold the bake used. Per kind of draw the rule is the bake's:
//   a static or skinned cut-out (shaders/rt_scene_cut.comp): the coordinate of attribute 8 through the 2 x 3 matrix, the alpha (a) of the first colour texture, level 0 by the
//     bake, `>= threshold` is opaque; a coordinate that is not finite makes the whole triangle opaque (the bake sets every bit), so the exact test says opaque too
//   a mesh card (shaders/rt_scene_omm.comp): the coordinates and layer of the card soup (rt_hitrec_math.h's kCardWords), a point outside the open unit square is transparent,
//     else the alpha of the array texture at that layer `>= threshold`
// Wherever the record has nothing to test by (no record, a slot that is none, a read out of range) the answer is "solid", which is what the bits alone say. The answer is
// never "solid" where the bits are clear: the test runs only in cells the bits cover.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "rt_hitrec_math.h"

namespace rt_alphax {

constexpr uint32_t kStride = 5;   // (uvec4s an instance's record takes in the table)
constexpr uint32_t kHeader = 2;   // (uvec4s the table starts with: the live switch and the level of detail)
constexpr uint32_t kKindNone = 0, kKindStatic = rt_hitrec::kKindTextured, kKindCard = rt_hitrec::kKindCard, kKindHoles = 4;   // (kKindHoles: a terrain patch, rt_terrain_holes_math.h)

/// Why an instance that has bits has no exact record (it keeps the bits alone), for the status line
enum class Why : uint8_t {
    kExact,         // (it has one)
    kNoTexture,     // (the texture is not there, or the bindless table cannot borrow it: not uploaded, rendered by the GPU, sparse, a cube, or the table is full)
    kNoCoordinates, // (the draw's coordinate is in a format we do not read, or its range is negative or empty)
    kUnreadable,    // (the indices or the coordinate stream are in no buffer, or in one whose address is not a multiple of 4, or too short)
    kNoSoup,        // (a mesh draw whose cards' coordinates were not kept)
    kOutline,       // (a mesh draw's outline-only cards: no texture to look at)
    kOff,           // (the exact test is not built: bits alone)
    kCount
};

/// One instance of the top level. std430: five uvec4s in shaders/rt_alpha.glsl (rt_alpha_exact). Kind 1: the draw's coordinates as rt_hitrec_math.h's Rec has them (index,
/// vertex, stride, vertices, prims, base_vertex, flags' wide bit and format, m); kind 3: `index` is the card soup's address, `prims` its triangles
struct Rec {
    uint32_t index[2];     // 0: the draw's first index (kind 1), or the soup (kind 3), a device address, low word first
    uint32_t vertex[2];    // 8: the coordinate of vertex 0 of the stream, a device address (kind 1)
    uint32_t stride;       // 16
    uint32_t vertices;     // 20: vertices whose coordinate may be read
    uint32_t prims;        // 24: triangles whose indices (kind 1) or soup words (kind 3) may be read
    uint32_t base_vertex;  // 28
    uint32_t flags;        // 32: bits 0..3 the kind, bit 4 32-bit indices, bits 8..15 the coordinate's format
    uint32_t slot;         // 36: the bindless table's slot of the alpha texture (rt_hitrec_math.h's kNoSlot: none)
    uint32_t threshold;    // 40: alpha at or over it is opaque (a float's bits)
    uint32_t spare;        // 44
    float m[6];            // 48: the coordinate's 2 x 3 matrix (kind 1)
    uint32_t pad[2];       // 72
};
static_assert(sizeof(Rec) == 16 * kStride, "shaders/rt_alpha.glsl's AlphaExact is five uvec4s an instance");

inline Rec none() {
    Rec r{};
    r.slot = rt_hitrec::kNoSlot;
    return r;
}

/// What the scene knows of a cut-out draw (vk_rt_hit.h's Source, with the addresses of this recording)
struct CutInputs {
    uint64_t index_address = 0;    // (the draw's first index; 0: in no buffer)
    uint32_t index_unit = 0;       // (2 or 4)
    uint32_t count = 0;            // (indices)
    int64_t base_vertex = 0;
    uint64_t vertex_address = 0;   // (the coordinates' stream, as bound; 0: in no buffer)
    uint64_t vertex_bytes = 0;
    uint32_t stride = 0, offset = 0, format = 0;
    uint32_t slot = rt_hitrec::kNoSlot;
    float m[6] = {1, 0, 0, 1, 0, 0};
    float threshold = 0.5f;
};

/// A static or skinned cut-out's record, by rt_hitrec_math.h's own rules for what a shader may read (make_base); the reason it has none
inline Why make_cut(const CutInputs& in, Rec* out) {
    *out = none();
    if (in.base_vertex < 0 || in.base_vertex > 0x7fffffff) return Why::kNoCoordinates;
    rt_hitrec::Inputs h;
    h.cls = rt_hitrec::kStatic;
    h.index_address = in.index_address, h.index_unit = in.index_unit, h.count = in.count, h.base_vertex = static_cast<uint32_t>(in.base_vertex);
    h.vertex_address = in.vertex_address, h.vertex_bytes = in.vertex_bytes, h.stride = in.stride, h.offset = in.offset, h.format = in.format;
    h.has_uv = true, h.has_colour = true, h.slot = in.slot;
    std::memcpy(h.m, in.m, sizeof h.m);
    const rt_hitrec::Rec r = rt_hitrec::make_base(h);
    if (rt_hitrec::kind_of(r) == rt_hitrec::kKindNone) return rt_hitrec::why_of(r) == rt_hitrec::kWhyAddress ? Why::kUnreadable : Why::kNoCoordinates;
    if (rt_hitrec::kind_of(r) != rt_hitrec::kKindTextured) return Why::kNoTexture;
    for (const float f : in.m)   // (the bake takes the matrix as it is; one that is not finite has no coordinate to test by)
        if (!std::isfinite(f)) return Why::kNoCoordinates;
    out->index[0] = r.index[0], out->index[1] = r.index[1], out->vertex[0] = r.vertex[0], out->vertex[1] = r.vertex[1];
    out->stride = r.stride, out->vertices = r.vertices, out->prims = r.prims, out->base_vertex = r.base_vertex;
    out->flags = rt_hitrec::kKindTextured | (rt_hitrec::wide_of(r) ? 16u : 0u) | rt_hitrec::format_of(r) << 8;
    out->slot = r.slot;
    std::memcpy(&out->threshold, &in.threshold, 4);
    std::memcpy(out->m, r.m, sizeof out->m);
    return Why::kExact;
}

/// A terrain patch's record (kind 4): the map's slot, the hole threshold, and the matrix that takes the world's (x, z) to the map's coordinate (u = m0 x + m2 z + m4, v = m1 x + m3 z + m5, the
/// layout the static draws' matrix has in the shader). prims: the patch's triangles (the shader's range check)
inline Why make_holes(uint32_t map_slot, uint32_t prims, float threshold, const float m[6], Rec* out) {
    *out = none();
    for (int i = 0; i < 6; i++)
        if (!std::isfinite(m[i])) return Why::kNoCoordinates;
    if (map_slot == rt_hitrec::kNoSlot) return Why::kNoTexture;
    out->prims = prims, out->flags = kKindHoles, out->slot = map_slot;
    std::memcpy(&out->threshold, &threshold, 4);
    std::memcpy(out->m, m, sizeof out->m);
    return Why::kExact;
}

/// A mesh card draw's record (kind 3): the soup, its triangles, the card array's slot and the bake's threshold
inline Why make_card(uint64_t soup, uint32_t prims, uint32_t slot, float threshold, Rec* out) {
    *out = none();
    if (!soup || !prims || (soup & 3u)) return Why::kNoSoup;
    if (slot == rt_hitrec::kNoSlot) return Why::kNoTexture;
    out->index[0] = static_cast<uint32_t>(soup), out->index[1] = static_cast<uint32_t>(soup >> 32);
    out->prims = prims, out->flags = rt_hitrec::kKindCard, out->slot = slot;
    std::memcpy(&out->threshold, &threshold, 4);
    return Why::kExact;
}

// ---- the blockers only the static shadow map draws
/// The bits of rt_hit::Rec::exact
constexpr uint32_t kHasExact = 1u, kFarOnly = 2u;
/// The header word 0's bit of the blockertest=2 control (rt_ao_trace.comp: the sun query's mask without kBlocker)
constexpr uint32_t kTestMask = 4u;
/// A sun ray's receiver is near when it is within `near_metres` of the camera (0: the rule is off, no receiver is near)
inline bool receiver_near(float distance, float near_metres) { return near_metres > 0.0f && distance <= near_metres; }
/// The candidate loop's first decision (shaders/rt_alpha.glsl's rt_alpha_solid): a far-only instance's candidate is passed over (not committed) when the ray's receiver is near, whatever
/// its bits; every other candidate goes on to the bits. true: passed over
inline bool far_only_passes(uint32_t exact_word, bool near_receiver) { return (exact_word & kFarOnly) != 0u && near_receiver; }

// ---- the live switch and the level of detail ---------------------------------------------------------------------------------------------------
/// The table's header (two uvec4s), written every frame: word 0 bit 0 the test runs, 1 the level's bias, 2 the distance it starts to grow at, 3 its largest
struct Tune {
    bool on = true;
    float lod_bias = 0.0f;     // (added to the level, whatever the distance)
    float lod_near = 24.0f;    // (metres: at this distance from the camera plus the distance along the ray the level is 1)
    float lod_max = 6.0f;
    bool blocker_mask_test = false;   // (blockertest=2, a control: the sun query's mask drops kBlocker in the shader, the picture the rule should come near)
    bool holes = true;            // (holes=0|1: a terrain patch is open at the game's holes; off, it is placed solid whole, as it was: vk_rt_holes.h)
    float blocker_near = 50.0f;   // (metres: a blocker only the static shadow map draws counts for a sun ray whose receiver is further from the camera than this; 0: it counts everywhere)
};

/// The level a candidate is looked at: the texture's own detail (0) near the camera, one level more each time the distance from the camera (the receiver's) plus the
/// ray's own doubles past lod_near, plus the bias; shaders/rt_alpha.glsl's rt_alpha_exact is the same line
inline float lod_of(const Tune& t, float camera_distance, float along) {
    const float l = std::log2(1.0f + (camera_distance + along) / std::fmax(t.lod_near, 0.001f)) + t.lod_bias;
    return l < 0.0f ? 0.0f : l > t.lod_max ? t.lod_max : l;
}

inline void header_words(const Tune& t, bool usable, uint32_t out[8]) {
    for (uint32_t i = 0; i < 8; i++) out[i] = 0;
    out[0] = (t.on && usable ? 1u : 0u) | (t.blocker_mask_test ? kTestMask : 0u);   // (bit 0 the exact test runs; the diagnostics' bits are the shaders' too)
    std::memcpy(&out[1], &t.lod_bias, 4), std::memcpy(&out[2], &t.lod_near, 4), std::memcpy(&out[3], &t.lod_max, 4);
}

/// One word of the control file (rt_lamps' style: `name` or `name=value`) applied to a tune. Returns false for a word it does not know
inline bool apply_word(Tune& t, const char* w) {
    const auto value = [&](const char* name) -> const char* {
        const size_t l = std::strlen(name);
        return !std::strncmp(w, name, l) && w[l] == '=' ? w + l + 1 : nullptr;
    };
    const auto clamp = [](float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; };
    const char* v;
    if (!std::strcmp(w, "off") || ((v = value("exact")) && std::atoi(v) == 0)) t.on = false;
    else if (!std::strcmp(w, "on") || ((v = value("exact")) && std::atoi(v) != 0)) t.on = true;
    else if ((v = value("lod"))) t.lod_bias = clamp(static_cast<float>(std::atof(v)), -8.0f, 12.0f);
    else if ((v = value("lodnear"))) t.lod_near = clamp(static_cast<float>(std::atof(v)), 0.1f, 100000.0f);
    else if ((v = value("lodmax"))) t.lod_max = clamp(static_cast<float>(std::atof(v)), 0.0f, 16.0f);
    else if ((v = value("holes"))) t.holes = std::atoi(v) != 0;
    else if ((v = value("blockertest"))) t.blocker_mask_test = std::atoi(v) == 2;
    else if ((v = value("blockernear"))) t.blocker_near = clamp(static_cast<float>(std::atof(v)), 0.0f, 100000.0f);
    else return false;
    return true;
}

// ---- the reference of the shader's rule (for tests/test_rt_alphax.cpp: the same steps, on a memory of words) ------------------------------------
/// The Rec as rt_hitrec_math.h's Rec of kind 1, to read a hit's coordinate by its own hit_uv
inline rt_hitrec::Rec as_hit(const Rec& r) {
    rt_hitrec::Rec h = rt_hitrec::no_texture(0, rt_hitrec::kStatic);
    h.index[0] = r.index[0], h.index[1] = r.index[1], h.vertex[0] = r.vertex[0], h.vertex[1] = r.vertex[1];
    h.stride = r.stride, h.vertices = r.vertices, h.prims = r.prims, h.base_vertex = r.base_vertex;
    h.flags = rt_hitrec::flags_of(rt_hitrec::kKindTextured, (r.flags & 16u) != 0, (r.flags >> 8) & 255u, 0, rt_hitrec::kStatic);
    h.slot = r.slot;
    std::memcpy(h.m, r.m, sizeof h.m);
    return h;
}

/// Whether a candidate in a covered cell is solid (shaders/rt_alpha.glsl's rt_alpha_exact): `read(address)` the 32-bit word at a 4-aligned address, `alpha(slot, u, v,
/// layer, lod)` the texture's alpha. b1, b2: the candidate's barycentrics of the corners 1 and 2
template <class Read, class Alpha>
inline bool solid(const Rec& r, uint32_t prim, float b1, float b2, float lod, Read&& read, Alpha&& alpha) {
    if ((r.flags & 15u) != kKindStatic && (r.flags & 15u) != kKindCard) return true;
    if (r.slot >= 0xffffu || prim >= r.prims) return true;
    float threshold;
    std::memcpy(&threshold, &r.threshold, 4);
    rt_hitrec::Uv uv;
    float layer = 0.0f;
    if ((r.flags & 15u) == kKindCard) {
        const uint64_t at = (r.index[0] | static_cast<uint64_t>(r.index[1]) << 32) + static_cast<uint64_t>(prim) * rt_hitrec::kCardWords * 4;
        if (read(at + 28) == 0u) return true;
        float f[7];
        for (uint32_t k = 0; k < 7; k++) f[k] = rt_hitrec::bits_to_float(read(at + 4ull * k));
        const float w0 = 1.0f - b1 - b2;
        uv = {w0 * f[0] + b1 * f[2] + b2 * f[4], w0 * f[1] + b1 * f[3] + b2 * f[5]};
        layer = f[6];
        if (!std::isfinite(uv.u) || !std::isfinite(uv.v) || !std::isfinite(layer)) return true;
        if (uv.u <= 0.0f || uv.u >= 1.0f || uv.v <= 0.0f || uv.v >= 1.0f) return false;
    } else {
        if (!rt_hitrec::hit_uv(as_hit(r), prim, b1, b2, read, &uv)) return true;
    }
    return alpha(r.slot, uv.u, uv.v, layer, lod) >= threshold;
}

}   // namespace rt_alphax
