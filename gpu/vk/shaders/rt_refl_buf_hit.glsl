// (ours, not #727's) The hit's colour from the game's own textures, for the reflection buffer's trace pass (rt_refl_buf_trace.comp, -DHIT): rt_refl_hit.glsl of the branch feat/rt-refl-hit, which
// reads the same in a fragment shader, here in the one compute pass, so that its size costs no lit pipeline anything (no linker parts: no set renumbering, no if-chain in place of OpSwitch).
// For the hit's instance (rayQueryGetIntersectionInstanceIdEXT) the record of vk_rt_hitrec.cpp (rt_hitrec_math.h's Rec) says where the triangle's texture coordinates are in the game's vertex
// memory (read by device address), and the program's base colour as a residual of the table of residuals (rt_recipe_eval.glsl's ops: the recipe the program's SPIR-V was read for, folded with the
// draw's words); the textures are read through the bindless table (vk_rt_bindless.cpp: set 1). The same reads as rt_hit_debug.comp's hit_recipe, hit_uv, hit_card and hit_ground, with the texture's
// level chosen by the ray's cone and the triangle's own texel density (rth_level) instead of 0, and the ops read from the table as they run.
// Declared by the including shader before this file: HB (the first of the bindings this file and the hit's other buffers take), hx (the block: hit.x the mode 0 off, 1 on, 2 on without the
// one-texture guess; hit.y the most ops of a residual it runs; hit.z the texture's level bias; hit.w the table's slots).
// Where this has no answer (no record, no texture the table could borrow, a coordinate out of range, a residual longer than hx.hit.y allows) the mean albedo stays.
#include "rt_recipe_eval.glsl"

struct RthRec {   // (rt_hitrec_math.h's Rec: 208 bytes)
    uvec2 index;          // 0: the draw's first index, a device address (a mesh card's: the soup's)
    uvec2 vertex;         // 8: the coordinate of the stream's vertex 0
    uint stride;          // 16
    uint vertices;        // 20
    uint prims;           // 24
    uint base_vertex;     // 28
    uint flags;           // 32: kind (bits 0..3: 1 textured, 2 the coordinate alone, 3 a mesh card, 4 the ground), 32-bit indices (4), format (8..15)
    uint slot;            // 36
    float m[6];           // 40
    uvec2 program;        // 64
    uint xflags;          // 72
    uint spare;           // 76
    uvec2 vcol;           // 80
    uint vcol_stride;     // 88
    uint vcol_vertices;   // 92
    uint resid;           // 96: the residual's entry (0xffffffff: none)
    uint rflags;          // 100: the recipe's state (bits 0..3), 16: the channel order is a guess
    uint sfmt;            // 104
    uint rslot45;         // 108
    uvec2 s_addr[4];      // 112
    uint s_stride[4];     // 144
    uint s_count[4];      // 160
    uint rslot[4];        // 176
    uint alpha_slot;      // 192
    uint alpha_info;      // 196
    float alpha_ref;      // 200
    uint alpha_desc;      // 204
};
struct RthResid {   // (rt_hitrec_math.h's Resid: 1200 bytes)
    uint op[256];
    uint meta;
    uint smeta;
    float m[36];
    float layer[6];
};
layout(binding = HB + 0, std430) readonly buffer ReflHitRecs { RthRec rec[]; } rth_recs;
layout(binding = HB + 1, std430) readonly buffer ReflHitResids { RthResid res[]; } rth_resids;
layout(set = 1, binding = 0) uniform texture2DArray rt_tex[];   // (the bindless table: vk_rt_bindless.cpp, set 1 of this pass)
layout(set = 1, binding = 1) uniform sampler rt_smp;
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RthWords { uint w[]; };

// Where the colour came from (rt_refl_src, for the debug picture reflc): 0 no record, 1 a residual that is exact, 2 a residual that is approximate, 3 the one
// colour texture at the record's coordinate, 4 a mesh card, 5 the ground, 6 a record that could not be used, 7 switched off, 99 not a flat-lit hit
uint rt_refl_src = 99u;

const uint RTH_NONE = 0u, RTH_EXACT = 1u, RTH_APPROX = 2u, RTH_TEXTURE = 3u, RTH_CARD = 4u, RTH_GROUND = 5u, RTH_UNUSED = 6u, RTH_OFF = 7u;

/// The bytes (1 to 4) at any address, little endian: the word that holds the first and, only when the value runs into it, the next
uint rth_value(uint64_t address, uint bytes) {
    const uint64_t base = address & ~3ul;
    const uint shift = uint(address & 3ul) * 8u;
    const uint lo = RthWords(base).w[0];
    if (shift != 0u && shift / 8u + bytes > 4u) return (lo >> shift) | (RthWords(base + 4ul).w[0] << (32u - shift));
    return lo >> shift;
}

/// A coordinate from its first and next four bytes (rt_hitrec_math.h's decode_uv)
vec2 rth_uv(uint format, uint lo, uint hi) {
    if (format == 0x16u) return vec2(uintBitsToFloat(lo), uintBitsToFloat(hi));   // RG32F
    if (format == 0x11u) return unpackHalf2x16(lo);                               // RG16F
    if (format == 0x12u) return unpackUnorm2x16(lo);                              // RG16
    if (format == 0x13u) return unpackSnorm2x16(lo);                              // RG16SN
    if (format == 0x0du) return unpackUnorm4x8(lo & 0xffffu).xy;                  // RG8
    return vec2(0.0);
}

/// A vertex attribute's four components from the address of its value at a vertex: a coordinate's two, or an RGBA8 colour's four
vec4 rth_stream(uint64_t address, uint format) {
    const uint lo = rth_value(address, format == 0x0du ? 2u : 4u);
    if (format == 0x25u) return unpackUnorm4x8(lo);
    const uint hi = format == 0x16u ? rth_value(address + 4ul, 4u) : 0u;
    return vec4(rth_uv(format, lo, hi), 0.0, 0.0);
}

/// The texture's level for a hit: how many texels its footprint covers. width: the ray cone's width at the hit, world units; area: the triangle's area in the world
/// (0: not known, the build has no position fetch); uv_area: its area in the texture's coordinate. Level 0 is the finest. With the triangle: the texels a world unit
/// has there, sqrt(uv_area * texels / area), times the width. Without: a texture of 64 texels a metre
float rth_level(uint slot, float uv_area, float width, float area) {
    float density = 64.0;
    if (area > 0.0) {
        const vec2 size = vec2(textureSize(rt_tex[nonuniformEXT(slot)], 0).xy);
        density = sqrt(uv_area * size.x * size.y / area);
    }
    return clamp(log2(max(width * density, 1.0)) + hx.hit.z, 0.0, 12.0);
}
float rth_cross(vec2 a, vec2 b, vec2 c) { return 0.5 * abs((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)); }
vec4 rth_sample(uint slot, vec2 uv, float layer, float level) {
    return textureLod(sampler2DArray(rt_tex[nonuniformEXT(slot)], rt_smp), vec3(uv, layer), level);
}

/// A mesh card hit (kind 3): the coordinate and layer from the card soup. Returns false when there is none
bool rth_card(uint instance, uint prim, vec2 bary, float width, float area, out vec3 colour) {
    colour = vec3(0.0);
    const uint slot = rth_recs.rec[instance].slot;
    if (prim >= rth_recs.rec[instance].prims || slot >= uint(hx.hit.w)) return false;
    RthWords soup = RthWords(packUint2x32(rth_recs.rec[instance].index) + uint64_t(prim) * 32ul);
    if (soup.w[7] == 0u) return false;   // (the triangle's records were not valid when the soup was made)
    const vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    const vec2 c0 = vec2(uintBitsToFloat(soup.w[0]), uintBitsToFloat(soup.w[1])), c1 = vec2(uintBitsToFloat(soup.w[2]), uintBitsToFloat(soup.w[3])),
               c2 = vec2(uintBitsToFloat(soup.w[4]), uintBitsToFloat(soup.w[5]));
    const vec2 p = w.x * c0 + w.y * c1 + w.z * c2;
    const float layer = uintBitsToFloat(soup.w[6]);
    if (any(isnan(p)) || any(isinf(p)) || isnan(layer) || isinf(layer)) return false;
    colour = rth_sample(slot, clamp(p, vec2(0.0), vec2(1.0)), layer, rth_level(slot, rth_cross(c0, c1, c2), width, area)).rgb;
    return true;
}

/// A resid entry's word k (0 to 299), whatever it holds: the ground's table of materials is packed in the words of an entry
uint rth_resid_word(uint entry, uint k) {
    if (k < 256u) return rth_resids.res[entry].op[k];
    if (k == 256u) return rth_resids.res[entry].meta;
    if (k == 257u) return rth_resids.res[entry].smeta;
    return floatBitsToUint(k < 294u ? rth_resids.res[entry].m[k - 258u] : rth_resids.res[entry].layer[k - 294u]);
}

/// A ground hit (kind 4): the world's x and z through the record's matrix name the map's texel, whose red is the material id; its layer and scale are in the patch's table
bool rth_ground(uint instance, vec3 world, float width, out vec3 colour) {
    colour = vec3(0.0);
    const uint slot = rth_recs.rec[instance].slot, map = rth_recs.rec[instance].rslot[0], entry = rth_recs.rec[instance].resid;
    if (slot >= uint(hx.hit.w) || map >= uint(hx.hit.w) || entry >= uint(rth_resids.res.length())) return false;
    const vec2 at = vec2(rth_recs.rec[instance].m[0] * world.x + rth_recs.rec[instance].m[2] * world.z + rth_recs.rec[instance].m[4],
                         rth_recs.rec[instance].m[1] * world.x + rth_recs.rec[instance].m[3] * world.z + rth_recs.rec[instance].m[5]);
    const ivec2 size = textureSize(rt_tex[nonuniformEXT(map)], 0).xy;
    const ivec2 texel = clamp(ivec2(floor(at * vec2(size))), ivec2(0), size - 1);   // (the game's map is read at the nearest texel)
    const uint id = uint(texelFetch(rt_tex[nonuniformEXT(map)], ivec3(texel, 0), 0).r * 255.0 + 0.5);
    if (id >= 124u) return false;   // (a hole)
    const float layer = float((rth_resid_word(entry, id >> 2u) >> ((id & 3u) * 8u)) & 0xffu);
    const vec2 scale = vec2(uintBitsToFloat(rth_resid_word(entry, 31u + 2u * id)), uintBitsToFloat(rth_resid_word(entry, 32u + 2u * id)));
    const vec2 uv = world.xz * scale;
    if (any(isnan(uv)) || any(isinf(uv))) return false;
    const vec2 tex = vec2(textureSize(rt_tex[nonuniformEXT(slot)], 0).xy);
    colour = rth_sample(slot, uv, layer, clamp(log2(max(width * max(scale.x * tex.x, scale.y * tex.y), 1.0)) + hx.hit.z, 0.0, 12.0)).rgb;
    return true;
}

/// A static or skinned draw's one colour texture at the triangle's coordinate through the record's matrix (the old picture of hitc): the guess for a draw with no residual
bool rth_texture(uint instance, uint prim, vec2 bary, float width, float area, out vec3 colour) {
    colour = vec3(0.0);
    const uint kind = rth_recs.rec[instance].flags & 15u, slot = rth_recs.rec[instance].slot, stride = rth_recs.rec[instance].stride;
    if (kind != 1u || slot >= uint(hx.hit.w) || prim >= rth_recs.rec[instance].prims || stride == 0u) return false;
    const bool wide = (rth_recs.rec[instance].flags & 16u) != 0u;
    const uint unit = wide ? 4u : 2u, format = (rth_recs.rec[instance].flags >> 8) & 255u;
    if (format != 0x16u && format != 0x11u && format != 0x12u && format != 0x13u && format != 0x0du) return false;
    const uint64_t ia = packUint2x32(rth_recs.rec[instance].index), va = packUint2x32(rth_recs.rec[instance].vertex);
    vec2 c[3];
    for (uint k = 0u; k < 3u; k++) {
        uint index = rth_value(ia + uint64_t(prim * 3u + k) * uint64_t(unit), unit);
        if (!wide) index &= 0xffffu;
        const uint64_t v = uint64_t(rth_recs.rec[instance].base_vertex) + uint64_t(index);
        if (v >= uint64_t(rth_recs.rec[instance].vertices)) return false;
        const uint64_t a = va + v * uint64_t(stride);
        const uint lo = rth_value(a, format == 0x0du ? 2u : 4u);
        const uint hi = format == 0x16u ? rth_value(a + 4ul, 4u) : 0u;
        c[k] = rth_uv(format, lo, hi);
    }
    const vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    const vec2 p = w.x * c[0] + w.y * c[1] + w.z * c[2];
    if (any(isnan(p)) || any(isinf(p))) return false;
    const float m0 = rth_recs.rec[instance].m[0], m1 = rth_recs.rec[instance].m[1], m2 = rth_recs.rec[instance].m[2], m3 = rth_recs.rec[instance].m[3];
    const vec2 uv = vec2(m0 * p.x + m2 * p.y + rth_recs.rec[instance].m[4], m1 * p.x + m3 * p.y + rth_recs.rec[instance].m[5]);
    if (any(isnan(uv)) || any(isinf(uv))) return false;
    colour = rth_sample(slot, uv, 0.0, rth_level(slot, rth_cross(c[0], c[1], c[2]) * abs(m0 * m3 - m2 * m1), width, area)).rgb;
    return true;
}

/// A hit's base colour by the instance's residual (the same reads as rt_hit_debug.comp's hit_recipe): the corners' attributes the residual reads, each texture at its
/// coordinate through its matrix, the ops of rt_recipe_eval.glsl run one by one. Returns false when the instance has no residual, the residual has more ops than
/// hx.hit.y, a read is out of the record's range, or the colour is not finite
bool rth_recipe(uint instance, uint prim, vec2 bary, float width, float area, out vec3 colour) {
    colour = vec3(0.0);
    const uint entry = rth_recs.rec[instance].resid;
    if (entry >= uint(rth_resids.res.length()) || prim >= rth_recs.rec[instance].prims) return false;
    const uint meta = rth_resids.res[entry].meta, smeta = rth_resids.res[entry].smeta;
    const uint nops = min(meta & 255u, RR_MAX_OPS), nstreams = (smeta >> 12u) & 15u, nsamples = (smeta >> 16u) & 7u;
    if (nstreams > 4u || nsamples > 6u || nops > uint(hx.hit.y)) return false;
    const bool wide = (rth_recs.rec[instance].flags & 16u) != 0u;
    const uint unit = wide ? 4u : 2u;
    const uint64_t ia = packUint2x32(rth_recs.rec[instance].index);
    uint64_t v[3];
    for (uint k = 0u; k < 3u; k++) {
        uint index = rth_value(ia + uint64_t(prim * 3u + k) * uint64_t(unit), unit);
        if (!wide) index &= 0xffffu;
        v[k] = uint64_t(rth_recs.rec[instance].base_vertex) + uint64_t(index);
    }
    const vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    vec4 sv[4] = vec4[4](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec2 corner[12];   // (the three corners of each stream, for the texel density)
    float vtx[16] = float[16](0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    for (uint s = 0u; s < nstreams; s++) {
        const uint format = (rth_recs.rec[instance].sfmt >> (8u * s)) & 255u;
        const uint64_t base = packUint2x32(rth_recs.rec[instance].s_addr[s]);
        vec4 c[3];
        for (uint k = 0u; k < 3u; k++) {
            if (v[k] >= uint64_t(rth_recs.rec[instance].s_count[s])) return false;
            c[k] = rth_stream(base + v[k] * uint64_t(rth_recs.rec[instance].s_stride[s]), format);
            corner[s * 3u + k] = c[k].xy;
        }
        sv[s] = w.x * c[0] + w.y * c[1] + w.z * c[2];
        for (uint k = 0u; k < 4u; k++) vtx[s * 4u + k] = sv[s][k];
    }
    float smp[24] = float[24](0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    for (uint s = 0u; s < nsamples; s++) {
        const uint slot = s < 4u ? rth_recs.rec[instance].rslot[s] : (rth_recs.rec[instance].rslot45 >> (16u * (s - 4u))) & 0xffffu;
        if (slot >= uint(hx.hit.w)) return false;
        const uint stream = (smeta >> (2u * s)) & 3u;   // (the stream of sample s: 2 bits each)
        const vec4 a = sv[stream];
        const uint mi = 6u * s;
        const float m0 = rth_resids.res[entry].m[mi], m1 = rth_resids.res[entry].m[mi + 1u], m2 = rth_resids.res[entry].m[mi + 2u], m3 = rth_resids.res[entry].m[mi + 3u];
        const vec2 uv = vec2(m0 * a.x + m2 * a.y + rth_resids.res[entry].m[mi + 4u], m1 * a.x + m3 * a.y + rth_resids.res[entry].m[mi + 5u]);
        if (any(isnan(uv)) || any(isinf(uv))) return false;
        const float uv_area = rth_cross(corner[stream * 3u], corner[stream * 3u + 1u], corner[stream * 3u + 2u]) * abs(m0 * m3 - m2 * m1);
        const vec4 t = rth_sample(slot, uv, rth_resids.res[entry].layer[s], rth_level(slot, uv_area, width, area));
        for (uint k = 0u; k < 4u; k++) smp[s * 4u + k] = t[k];
    }
    const uint outs = meta >> 8u;
    float r[128];
    for (uint k = 0u; k < nops; k++) {
        const uint word = rth_resids.res[entry].op[2u * k], op = word & 255u, a = (word >> 8u) & 255u, b = (word >> 16u) & 255u, c = word >> 24u;
        float value = 0.0;
        if (op == RR_LIT) value = uintBitsToFloat(rth_resids.res[entry].op[2u * k + 1u]);
        else if (op == RR_SAMPLE) value = smp[(a < 6u ? a : 5u) * 4u + (b & 3u)];
        else if (op == RR_VERT) value = vtx[(a & 3u) * 4u + (b & 3u)];
        else value = rr_op(op, a < k ? r[a] : 0.0, b < k ? r[b] : 0.0, c < k ? r[c] : 0.0);
        r[k] = value;
    }
    const uint o0 = (outs & 255u) % RR_MAX_OPS, o1 = ((outs >> 8u) & 255u) % RR_MAX_OPS, o2 = ((outs >> 16u) & 255u) % RR_MAX_OPS;
    colour = vec3(o0 < nops ? r[o0] : 0.0, o1 < nops ? r[o1] : 0.0, o2 < nops ? r[o2] : 0.0);
    return !(any(isnan(colour)) || any(isinf(colour)));
}

/// The colour the lookup lights a flat-lit top level's hit by, in place of its instance's mean albedo (mean): the game's own base colour at the hit where the record
/// has one and it can be read. width: the ray cone's width at the hit (world units); area: the triangle's area in the world (0: not known). src: which way it came
/// (rt_refl_src's numbers)
vec3 rt_refl_hit_albedo(uint instance, uint prim, vec2 bary, vec3 world, float width, float area, vec3 mean, out uint src) {
    src = RTH_NONE;
    if (instance >= uint(rth_recs.rec.length())) return mean;
    const uint kind = rth_recs.rec[instance].flags & 15u, state = rth_recs.rec[instance].rflags & 15u;
    vec3 colour;
    src = RTH_UNUSED;
    if (kind == 0u && state == 0u) {   // (no record made for the instance)
        src = RTH_NONE;
        return mean;
    }
    if (kind == 3u) {
        if (rth_card(instance, prim, bary, width, area, colour)) src = RTH_CARD;
        return src == RTH_CARD ? colour : mean;
    }
    if (kind == 4u) {
        if (rth_ground(instance, world, width, colour)) src = RTH_GROUND;
        return src == RTH_GROUND ? colour : mean;
    }
    // (a residual whose channel order is the analyser's guess is not used: its red and blue may be swapped; the one texture is as good a guess)
    if ((state == 1u || state == 2u) && (rth_recs.rec[instance].rflags & 16u) == 0u && rth_recipe(instance, prim, bary, width, area, colour)) {
        src = state == 1u ? RTH_EXACT : RTH_APPROX;
        return colour;
    }
    if (hx.hit.x < 1.5 && rth_texture(instance, prim, bary, width, area, colour) && !(any(isnan(colour)) || any(isinf(colour)))) {
        src = RTH_TEXTURE;
        return colour;
    }
    return mean;
}
