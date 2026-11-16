#version 460
// The reflection buffer's lookup (vk_rt_refl_buf.cpp, rt_refl_buf_policy.h, docs/ray-tracing.md, Reflection buffer; ours, not #727's): what rt_refl_spirv.h links into the game's lit fragment
// modules at their specular environment lookup, with RX_VK_RT_REFL_WAY=buffer, in place of rt_refl_lookup.frag. The same contract (rt_refl_spirv.h): the five rt_refl_in_* / rt_refl_out
// globals, the function rt_refl_main() called right after the game's lookup, the set 7 below a placeholder the linker writes the program's free set over. There is no ray here, no quad
// operation and no march: a lit pixel STORES a request (the ray's origin and vector, the roughness, flags) into storage images, for the compute pass (rt_refl_buf_trace.comp) to trace
// at the start of the next frame.
// The first part of rt_refl_main is rt_refl_lookup.frag's own (the pixel's place, the surface's normal from its neighbours, the vector kept above it, the origin's offset, the roughness gate),
// because derivatives need uniform control flow and the request must be what the inline lookup would have traced.
// OUTCOME: on a sampled frame (rb.kind.w) each fragment stores how it came out (rt_refl_buf_policy.h Outcome) into an image the counting pass reads: the linker has no atomics.

// (the frame block of rt_refl_lookup.frag, the one #727's prepare() makes: bound here as it is, so that the limits, the strength, the decode and the camera are the same words)
layout(set = 7, binding = 0, std140, row_major) uniform ReflFrame {
    mat4 inv_view_proj;    // (this frame's, as drawn: gl_FragCoord to the world)
    mat4 prev_view_proj;   // (the world to the kept picture's clip space: the frame before's camera, as drawn)
    vec4 eye;              // (xyz: the camera; w: 1 for a draw into the scene's colour, 0 anything else: the lookup is the game's)
    vec4 size;             // (the scene's size, and 1 / it)
    vec4 sun;              // (xyz: towards the sun; w: 1 when the sun lights this scene)
    vec4 sun_light;        // (rgb: the sun's share of the scene's mean light on a hit lit flat, for one facing it; w: the kept picture,
                           //  0 not usable, 1 for its light level only, 2 its colours too: screen-space hits)
    vec4 ambient;          // (rgb: the ambient's share of it; w: 1 = a top level's hit on a material that lights itself takes its
                           //  colour from the kept picture where it is on it, as with screen-space hits; see rt_refl_trace)
    vec4 decode;           // (x: s, y: k of the game's decode rgb * pow(a, k) * s; z: the roughness limit of a program with a
                           //  material F0, where a rough reflection still weighs; w: the roughness from which such a pixel takes count.y rays)
    vec4 tune;             // (x: strength, y: the roughness past which the lookup is the game's, z: the ray's length, w: the cone's width)
    vec4 march;            // (x: steps at most, 0 no march; y: a surface's thickness as a share of its depth; z: texels a step;
                           //  w: texels of the kept picture a world unit covers at depth 1)
    ivec4 flags;           // (x: the debug picture, 0 none; y: the rays' instance mask; z: the frame's number; w: the dither, see rt_refl_main)
    ivec4 count;           // (x: rays a pixel: 1 is the vector itself, more are spread over the roughness's cone; y: rays of a rough
                           //  pixel of a program with a material F0; z: 1 = every ray marches, 0 = only one the top level misses;
                           //  w: neighbours share, 0 no, 1 pairs side by side, 2 the 2 x 2 quad: see rt_refl_main)
    vec4 near;             // (x: metres, y: metres a metre of the pixel's distance: a top level's hit nearer than x + y * distance
                           //  fades to the game's lookup; z: the scale of a hit's emission; w: a top level's hit lit flat is no brighter
                           //  than this times the kept picture around it, 0 no bound)
    vec4 sheen;            // (a gem's sphere map traced instead, rt_refl_sheen: x the gain, 0 none; y the map's tint; z the share)
} rf;
// (ours: a block a draw's class a frame)
layout(set = 7, binding = 1, std140, row_major) uniform BufFrame {
    mat4 reproj;     // (this frame's clip space to the one the buffer's requests were stored in)
    vec4 kind;       // (x: the draw's class, rt_refl_buf_policy.h kFlagBlended | kFlagWater | kFlagDepthWrite; y: 1 when the pass made a buffer this frame; z: the vector tolerance, a chord;
                     //  w: 1 on a sampled frame: the outcomes are stored)
    vec4 spare;
} rb;
layout(set = 7, binding = 2, rgba32ui) uniform writeonly uimage2D rt_refl_req0;     // (the origin's three words, the vector packed)
layout(set = 7, binding = 3, rgba8) uniform writeonly image2D rt_refl_req1;         // (the roughness, the flags, the geometric normal)
layout(set = 7, binding = 6, r8) uniform writeonly image2D rt_refl_outcome;         // (a sampled frame: the outcome over 255)

vec4 rt_refl_in_sample;
vec3 rt_refl_in_dir;
float rt_refl_in_rough;
float rt_refl_in_metal;   // (1: the program's environment BRDF takes F0 from the material (armour, water); 0: the fixed 0.04)
vec4 rt_refl_out;

const uint kFlagMetal = 1u, kFlagNormal = 16u, kFlagValid = 128u;   // (rt_refl_buf_policy.h)
const int kOutGate = 1, kOutNoBuffer = 2;

/// Octahedral encoding of a unit vector into -1..1 (rt_refl_buf_policy.h oct_encode, and the trace pass's)
vec2 oct_encode(vec3 v) {
    v /= abs(v.x) + abs(v.y) + abs(v.z);
    vec2 e = v.xy;
    if (v.z < 0.0) e = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

void note(ivec2 texel, int what) {
    if (rb.kind.w != 0.0) imageStore(rt_refl_outcome, texel, vec4(float(what) / 255.0));
}

void rt_refl_main() {
    rt_refl_out = rt_refl_in_sample;
    // (the pixel's place, and the surface's own normal from its neighbours: before any branch, as derivatives must be)
    const vec2 uv = gl_FragCoord.xy * rf.size.zw;
    const vec4 h = rf.inv_view_proj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, gl_FragCoord.z * 2.0 - 1.0, 1.0);
    const vec3 p = h.xyz / h.w;
    const vec3 face = cross(dFdx(p), dFdy(p));
    if (rf.eye.w == 0.0) return;
    const ivec2 texel = ivec2(gl_FragCoord.xy);
    const float rough = clamp(rt_refl_in_rough, 0.0, 1.0);
    // (the share of the traced answer: all of it up to 60 % of the limit, none at the limit)
    const bool metal = rt_refl_in_metal != 0.0;
    const float limit = metal ? max(rf.decode.z, rf.tune.y) : rf.tune.y;
    const float share = rf.tune.x * (1.0 - smoothstep(0.6 * limit, limit, rough));
    if (share <= 0.0 || !(h.w != 0.0)) {
        note(texel, kOutGate);
        return;
    }
    vec3 r = rt_refl_in_dir * vec3(1.0, 1.0, -1.0);
    const float rl = length(r);
    if (!(rl > 0.0)) return;
    r /= rl;
    const vec3 to_eye = rf.eye.xyz - p;
    const float far = length(to_eye);
    vec3 n = face;
    const float nl = length(n);
    if (nl > 0.0) {
        n /= nl;
        if (dot(n, to_eye) < 0.0) n = -n;
        // (a normal map may turn the vector into the surface it is on: kept just above it, as a mirror's cannot go below)
        const float below = dot(r, n);
        if (below < 0.02) r = normalize(r + n * (0.02 - below));
    } else {
        n = to_eye / max(far, 1e-6);
    }
    const vec3 o = p + n * (0.002 * far + 0.005);
    // the request
    const uint flags = uint(rb.kind.x + 0.5) | kFlagValid | (metal ? kFlagMetal : 0u) | (nl > 0.0 ? kFlagNormal : 0u);
    imageStore(rt_refl_req0, texel, uvec4(floatBitsToUint(o.x), floatBitsToUint(o.y), floatBitsToUint(o.z), packSnorm2x16(oct_encode(r))));
    imageStore(rt_refl_req1, texel, vec4(rough, float(flags) / 255.0, oct_encode(n) * 0.5 + 0.5));
    note(texel, kOutNoBuffer);
}

void main() { rt_refl_main(); }
