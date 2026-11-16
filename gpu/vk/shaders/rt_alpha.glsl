// The alpha test of a ray against the scene's top level, for a device with no opacity micromaps (vk_rt_hit.cpp, rt_hit_math.h).
// Included by every shader that traces the top level (rt_ao_trace.comp, rt_gi_trace.comp, rt_scene_debug.comp, rt_refl_lookup.frag),
// which, when built with -DALPHA, declare before it
//     rt_alpha_table: a buffer `AlphaTable { uvec4 rec[]; }`, a record an instance of the top level, by the instance's number
//                     (rayQueryGetIntersectionInstanceIdEXT): x the first word of its bits, y their level (0: none), z its triangles, w 1 when the instance has an exact record (EXACT)
//     rt_alpha_bits:  a buffer `AlphaBits { uint w[]; }`, the bits: a triangle's 4^level micro-triangles, one bit each (set: opaque)
// An instance with bits is not opaque to a ray (vk_rt_scene.cpp gives it FORCE_NO_OPAQUE; the rays here have no Opaque flag), so
// the ray query offers each triangle it meets as a candidate, and RT_PROCEED confirms it where its bits say so and passes it over
// where they do not. Every candidate is either confirmed or passed over, so the loop ends: rayQueryProceedEXT never returns the
// same candidate twice; and past kAlphaCap candidates the rest are all confirmed, so no ray looks at more than that many.
// EXACT (ours: -DALPHA -DEXACT, rt_alpha_exact_math.h, docs/ray-tracing.md): a candidate in a cell the bits cover is then looked at in the game's texture, as an any-hit
// shader would. The including shader declares, before this file, rt_alpha_exact: a buffer `AlphaExact { uvec4 rec[]; }` (two uvec4s of header, then five an instance: where the
// triangle's texture coordinates and its texture's slot in the bindless table are), and the extensions GL_EXT_buffer_reference, ..._int64 and GL_EXT_nonuniform_qualifier; this
// file declares the table's set 1 (vk_rt_bindless.cpp). A shader that has the distance of its rays' origin from the camera puts it in rt_alpha_dist (the texture's level grows with it).
// A shader not built with ALPHA does not include this: it defines RT_FLAGS (the flags as they are) and RT_PROCEED (a loop that takes no
// candidate) itself, so that it is what it was.

#ifdef ALPHA
const uint kAlphaCap = 64u;

/// The micro-triangle of the bird curve a point (barycentrics u, v of the triangle's corners 1 and 2) is in: a line for line copy
/// of rt_hit::micro_of (gpu/vk/rt_hit_math.h), which tests/test_rt_hit.cpp proves against the bake's centre_of by exhaustion
uint rt_alpha_micro(vec2 bary, uint level) {
    const uint n = 1u << level;
    const vec2 p = vec2(bary.x > 0.0 ? min(bary.x, 1.0) : 0.0, bary.y > 0.0 ? min(bary.y, 1.0) : 0.0) * float(n);
    uint cx = min(uint(p.x), n - 1u);
    const uint cy = min(uint(p.y), n - 1u);
    cx = min(cx, n - 1u - cy);
    const bool up = (p.x - float(cx)) + (p.y - float(cy)) <= 1.0 || cx + cy == n - 1u;
    const uint iw = n - 1u - cx - cy - (up ? 0u : 1u);
    uint fxh = 0u, fyh = 0u, index = 0u;
    for (int k = int(level) - 1; k >= 0; k--) {
        const uint sel = fxh | (fyh << 1) | (((cx >> k) & 1u) << 2) | (((cy >> k) & 1u) << 3) | (((iw >> k) & 1u) << 4);
        const uint d = ((sel < 16u ? 0x800f0205u : 0x5020f008u) >> (2u * (sel & 15u))) & 3u;
        fxh ^= d & 1u;
        fyh ^= (d & ~(d >> 1)) & 1u;
        index |= d << (2 * k);
    }
    return index;
}

/// Whether a candidate triangle is solid: the instance's number, the triangle's, the point's barycentrics, the candidates seen before
#ifdef EXACT
layout(set = 1, binding = 0) uniform texture2DArray rt_tex[];   // (the bindless table: vk_rt_bindless.cpp, as rt_hit_debug.comp's)
layout(set = 1, binding = 1) uniform sampler rt_smp;
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer RtWords { uint w[]; };
float rt_alpha_dist = 0.0;   // (metres from the camera to the ray's origin: set by the shader that knows it)

/// The bytes (1 to 4) at any address, little endian (rt_hit_debug.comp's value_at)
uint rt_value_at(uint64_t address, uint bytes) {
    const uint64_t base = address & ~3ul;
    const uint shift = uint(address & 3ul) * 8u;
    const uint lo = RtWords(base).w[0];
    if (shift != 0u && shift / 8u + bytes > 4u) return (lo >> shift) | (RtWords(base + 4ul).w[0] << (32u - shift));
    return lo >> shift;
}
/// A coordinate from its first and next four bytes (rt_hitrec_math.h's decode_uv)
vec2 rt_decode_uv(uint format, uint lo, uint hi) {
    switch (format) {
    case 0x16u: return vec2(uintBitsToFloat(lo), uintBitsToFloat(hi));
    case 0x11u: return unpackHalf2x16(lo);
    case 0x12u: return unpackUnorm2x16(lo);
    case 0x13u: return unpackSnorm2x16(lo);
    case 0x0du: return unpackUnorm4x8(lo & 0xffffu).xy;
    default: return vec2(0.0);
    }
}

/// Whether a candidate in a cell the bits cover is solid by the game's texture (rt_alpha_exact_math.h's solid, the same steps): true wherever there is nothing to
/// test it by, which is what the bits alone say. t: the candidate's distance along the ray
bool rt_alpha_texel(uint instance, uint prim, vec2 bary, float t, vec3 world) {
    const uvec4 head = rt_alpha_exact.rec[0];
    if ((head.x & 1u) == 0u) return true;
    const uint at = 2u + instance * 5u;
    if (at + 5u > uint(rt_alpha_exact.rec.length())) return true;
    const uvec4 a = rt_alpha_exact.rec[at], b = rt_alpha_exact.rec[at + 1u], c = rt_alpha_exact.rec[at + 2u];
    const uint kind = c.x & 15u;
    if ((kind != 1u && kind != 3u && kind != 4u) || c.y >= 0xffffu || prim >= b.z) return true;
    if (kind == 4u) {   // (a terrain patch: the map's texel at the candidate's own place, rt_terrain_holes_math.h: a hole where max(red, green) is over the threshold, the nearest texel, no level)
        const uvec4 md = rt_alpha_exact.rec[at + 3u], me = rt_alpha_exact.rec[at + 4u];
        const vec2 mu = vec2(uintBitsToFloat(md.x) * world.x + uintBitsToFloat(md.z) * world.z + uintBitsToFloat(me.x), uintBitsToFloat(md.y) * world.x + uintBitsToFloat(md.w) * world.z + uintBitsToFloat(me.y));
        if (any(isnan(mu)) || any(isinf(mu)) || any(isnan(world)) || any(isinf(world))) return true;
        const vec2 size = vec2(textureSize(sampler2DArray(rt_tex[nonuniformEXT(c.y)], rt_smp), 0).xy);
        const vec2 centre = (clamp(floor(mu * size), vec2(0.0), size - 1.0) + 0.5) / size;   // (a texel's centre: the linear sampler returns the texel itself)
        const vec4 texel = textureLod(sampler2DArray(rt_tex[nonuniformEXT(c.y)], rt_smp), vec3(centre, 0.0), 0.0);
        return max(texel.r, texel.g) <= uintBitsToFloat(c.z);
    }
    const vec3 w = vec3(1.0 - bary.x - bary.y, bary);
    vec2 uv;
    float layer = 0.0;
    if (kind == 3u) {   // (a mesh card: its coordinates and layer from the soup, eight words a triangle)
        RtWords soup = RtWords(packUint2x32(a.xy) + uint64_t(prim) * 32ul);
        if (soup.w[7] == 0u) return true;
        uv = w.x * vec2(uintBitsToFloat(soup.w[0]), uintBitsToFloat(soup.w[1])) + w.y * vec2(uintBitsToFloat(soup.w[2]), uintBitsToFloat(soup.w[3])) +
             w.z * vec2(uintBitsToFloat(soup.w[4]), uintBitsToFloat(soup.w[5]));
        layer = uintBitsToFloat(soup.w[6]);
        if (any(isnan(uv)) || any(isinf(uv)) || isnan(layer) || isinf(layer)) return true;
        if (uv.x <= 0.0 || uv.x >= 1.0 || uv.y <= 0.0 || uv.y >= 1.0) return false;   // (the bake's: outside the card's unit square is clear)
    } else {            // (a static or skinned cut-out: attribute 8 of the corners, through the matrix)
        const bool wide = (c.x & 16u) != 0u;
        const uint unit = wide ? 4u : 2u, format = (c.x >> 8) & 255u;
        if (b.x == 0u) return true;
        const uint64_t ia = packUint2x32(a.xy), va = packUint2x32(a.zw);
        vec2 corner[3];
        for (uint k = 0u; k < 3u; k++) {
            uint index = rt_value_at(ia + uint64_t(prim * 3u + k) * uint64_t(unit), unit);
            if (!wide) index &= 0xffffu;
            const uint64_t v = uint64_t(b.w) + uint64_t(index);
            if (v >= uint64_t(b.y)) return true;
            const uint64_t from = va + v * uint64_t(b.x);
            const uint lo = rt_value_at(from, format == 0x0du ? 2u : 4u);
            corner[k] = rt_decode_uv(format, lo, format == 0x16u ? rt_value_at(from + 4ul, 4u) : 0u);
        }
        const vec2 p = w.x * corner[0] + w.y * corner[1] + w.z * corner[2];
        if (any(isnan(p)) || any(isinf(p))) return true;
        const uvec4 d = rt_alpha_exact.rec[at + 3u], e = rt_alpha_exact.rec[at + 4u];
        uv = vec2(uintBitsToFloat(d.x) * p.x + uintBitsToFloat(d.z) * p.y + uintBitsToFloat(e.x), uintBitsToFloat(d.y) * p.x + uintBitsToFloat(d.w) * p.y + uintBitsToFloat(e.y));
        if (any(isnan(uv)) || any(isinf(uv))) return true;
    }
    const float lod = clamp(log2(1.0 + (rt_alpha_dist + t) / max(uintBitsToFloat(head.z), 0.001)) + uintBitsToFloat(head.y), 0.0, uintBitsToFloat(head.w));
    return textureLod(sampler2DArray(rt_tex[nonuniformEXT(c.y)], rt_smp), vec3(uv, layer), lod).a >= uintBitsToFloat(c.z);
}
#endif

#ifdef EXACT
bool rt_alpha_near = false;   // (the ray's receiver is within R of the camera: a far-only instance's candidates are passed over. Set by the sun ray's caller: rt_alpha_exact_math.h's receiver_near)
#endif

// (EXACT: a candidate's place in the world too, for a terrain patch's holes; the shaders without EXACT are what they were)
#ifdef EXACT
#define RT_WORLD_PARAM , vec3 world
#define RT_WORLD_ARG(q, t) , rayQueryGetWorldRayOriginEXT(q) + rayQueryGetWorldRayDirectionEXT(q) * (t)
#else
#define RT_WORLD_PARAM
#define RT_WORLD_ARG(q, t)
#endif

bool rt_alpha_solid(uint instance, uint prim, vec2 bary, uint seen, float t RT_WORLD_PARAM) {
#ifdef EXACT
    // (a blocker only the static shadow map draws, for a near receiver: not a caster there, whatever the cap says; rt_alpha_exact_math.h's far_only_passes)
    if (instance < uint(rt_alpha_table.rec.length()) && (rt_alpha_table.rec[instance].w & 2u) != 0u && rt_alpha_near) return false;
#endif
    if (seen >= kAlphaCap || instance >= uint(rt_alpha_table.rec.length())) return true;
    const uvec4 r = rt_alpha_table.rec[instance];
    if (r.y < 3u || r.y > 5u || prim >= r.z) return true;
    const uint micro = rt_alpha_micro(bary, r.y);
    const uint at = r.x + prim * (1u << (2u * r.y - 5u)) + (micro >> 5);
    if (at >= uint(rt_alpha_bits.w.length())) return true;
    if (((rt_alpha_bits.w[at] >> (micro & 31u)) & 1u) == 0u) return false;
#ifdef EXACT
    if ((r.w & 1u) != 0u) return rt_alpha_texel(instance, prim, bary, t, world);   // (the bits cover the cell: the texture says whether the point is solid)
#endif
    return true;
}

#define RT_FLAGS(flags) ((flags) & ~gl_RayFlagsOpaqueEXT)
#define RT_PROCEED(q) \
    for (uint rt_seen = 0u; rayQueryProceedEXT(q);) { \
        if (rt_alpha_solid(uint(rayQueryGetIntersectionInstanceIdEXT(q, false)), uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false)), \
                           rayQueryGetIntersectionBarycentricsEXT(q, false), rt_seen++, rayQueryGetIntersectionTEXT(q, false) RT_WORLD_ARG(q, rayQueryGetIntersectionTEXT(q, false)))) \
            rayQueryConfirmIntersectionEXT(q); \
    }
#endif
