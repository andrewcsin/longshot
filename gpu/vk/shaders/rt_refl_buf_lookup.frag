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
    mat4 req_view_proj;       // (the world to the clip space of the camera the buffer's requests were stored in: its w is the view depth there)
    mat4 req_inv_view_proj;   // (that camera's clip space to the world)
    vec4 req_eye;             // (xyz: that camera's place)
    vec4 kind;                // (x: the draw's class, rt_refl_buf_policy.h kFlagBlended | kFlagWater | kFlagDepthWrite; y: 1 when the pass made a buffer this frame; z: the vector tolerance, a chord;
                              //  w: 1 on a sampled frame: the outcomes are stored)
    vec4 spare;               // (x: the program's slot on a sampled frame, 1..127, stored beside the outcome; y: the search's radius in texels; z: 1 = the virtual position)
} rb;
layout(set = 7, binding = 2, rgba32ui) uniform writeonly uimage2D rt_refl_req0;     // (the origin's three words, the vector packed)
layout(set = 7, binding = 3, rgba8) uniform writeonly image2D rt_refl_req1;         // (the roughness, the flags, the geometric normal)
layout(set = 7, binding = 4) uniform sampler2D rt_refl_buf;                          // (what the pass traced for the requests of the frame before: rgb the radiance times its share, a the share)
layout(set = 7, binding = 5) uniform sampler2D rt_refl_buf2;                         // (the hit's distance, the reflecting surface's view depth in the camera the requests were stored in, the vector)
layout(set = 7, binding = 6, rgba8) uniform writeonly image2D rt_refl_outcome;         // (a sampled frame: the outcome over 255)

vec4 rt_refl_in_sample;
vec3 rt_refl_in_dir;
float rt_refl_in_rough;
float rt_refl_in_metal;   // (1: the program's environment BRDF takes F0 from the material (armour, water); 0: the fixed 0.04)
vec4 rt_refl_out;

const uint kFlagMetal = 1u, kFlagNormal = 16u, kFlagValid = 128u;   // (rt_refl_buf_policy.h)
const int kOutGate = 1, kOutNoBuffer = 2, kOutOffScreen = 3, kOutNoRequest = 4, kOutDepth = 5, kOutVector = 6, kOutTook = 7, kOutMiss = 8, kOutSearched = 9, kOutPlane = 10;

/// Octahedral encoding of a unit vector into -1..1 (rt_refl_buf_policy.h oct_encode, and the trace pass's)
vec2 oct_encode(vec3 v) {
    v /= abs(v.x) + abs(v.y) + abs(v.z);
    vec2 e = v.xy;
    if (v.z < 0.0) e = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return e;
}

/// Octahedral decoding of a vector from -1..1 (rt_refl_buf_policy.h oct_decode)
vec3 oct_decode(vec2 e) {
    vec3 v = vec3(e, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0) v.xy = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

/// The place of a request's reflecting surface, put back in the world from its texel and its view depth w1 in the requests' camera: the point whose clip x and y are the texel's NDC times w1 and whose
/// clip w is w1, the three equations of (x, y, w) rows of the requests' view-projection solved for the three coordinates. (Not from a point of the texel's ray taken at a fixed depth and scaled: that point
/// is a fraction of a metre from the eye, and the difference of two large world coordinates it is rebuilt from loses the digits the ray's direction needs: metres at the water's distance)
vec3 req_place(vec2 uvt, float w1) {
    const vec2 ndc = vec2(uvt.x * 2.0 - 1.0, 1.0 - uvt.y * 2.0);
    const mat4 m = rb.req_view_proj;   // (clip = m * position: the rows are the components across the columns)
    const vec3 r0 = vec3(m[0][0], m[1][0], m[2][0]), r1 = vec3(m[0][1], m[1][1], m[2][1]), r3 = vec3(m[0][3], m[1][3], m[2][3]);
    const vec3 b = vec3(ndc.x * w1 - m[3][0], ndc.y * w1 - m[3][1], w1 - m[3][3]);
    const vec3 c13 = cross(r1, r3), c30 = cross(r3, r0), c01 = cross(r0, r1);
    return (b.x * c13 + b.y * c30 + b.z * c01) / dot(r0, c13);
}

/// Whether a request's reflecting surface is on this pixel's tangent plane (rt_refl_buf_policy.h plane_agrees). uvt: the texel's centre in the requests' camera; w1: the depth its request holds
bool plane_ok(vec2 uvt, float w1, vec3 p, vec3 n, float far, float foot) {
    return abs(dot(n, req_place(uvt, w1) - p)) <= 0.03 * far + 0.05 + 1.5 * foot;
}

void note(ivec2 texel, int what) {
    if (rb.kind.w != 0.0) imageStore(rt_refl_outcome, texel, vec4(float(what) / 255.0, rb.spare.x / 255.0, 0.0, 0.0));
}

void rt_refl_main() {
    rt_refl_out = rt_refl_in_sample;
    // (the pixel's place, and the surface's own normal from its neighbours: before any branch, as derivatives must be)
    const vec2 uv = gl_FragCoord.xy * rf.size.zw;
    const vec4 h = rf.inv_view_proj * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, gl_FragCoord.z * 2.0 - 1.0, 1.0);
    const vec3 p = h.xyz / h.w;
    const vec3 face = cross(dFdx(p), dFdy(p));
    // (the angle between the view rays of two pixels side by side: how far a pixel reaches on the surface it sees, for the plane test's slope allowance)
    const vec3 view_dir = normalize(p - rf.eye.xyz);
    const float pixel_angle = max(length(dFdx(view_dir)), length(dFdy(view_dir)));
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
    // THE BUFFER: what the pass traced at the start of this frame for the requests of the frame before. The surface's own place there (c0) says whether a request of this surface is there (its
    // depth, and the hit's distance it holds). A reflection is view dependent, so the texel to read is where the IMAGE was a frame ago: the eye, along the view ray, for the distance to the surface
    // plus that hit's distance, seen from the requests' camera (the virtual position: exact for a flat mirror and a camera that moves, and the same texel for a camera that stands). There the texel
    // and, where its request's vector is not near this pixel's (a rippled surface's own change), its neighbours are looked at: each must be on this surface's plane, and the best vector wins
    int outcome = kOutNoBuffer;
    vec4 got = vec4(0.0);   // (rgb the radiance times its share, a the share)
    float weight = 0.0;
    if (rb.kind.y != 0.0) {
        const vec4 c0 = rb.req_view_proj * vec4(p, 1.0);   // (the surface's place in the requests' camera: w is the view depth the requests hold. NOT the clip of this frame's pixel through a matrix product: that is the same clip, w 1)
        const vec2 uv0 = vec2(c0.x, -c0.y) / c0.w * 0.5 + 0.5;
        const ivec2 bsize = textureSize(rt_refl_buf, 0);
        if (!(c0.w > 0.05) || any(lessThan(uv0, vec2(0.0))) || any(greaterThanEqual(uv0, vec2(1.0)))) {
            outcome = kOutOffScreen;
        } else {
            const ivec2 t0 = min(ivec2(uv0 * vec2(bsize)), bsize - 1);   // (the surface's own texel: the depth test below says it holds this surface)
            const vec4 b20 = texelFetch(rt_refl_buf2, t0, 0);
            if (!(b20.y > 0.0)) {
                outcome = kOutNoRequest;   // (the pass wrote zeros: no request there)
            } else if (abs(b20.y - c0.w) > 0.05 * c0.w + 0.02) {   // (rt_refl_buf_policy.h depth_agrees: the global illumination's temporal test)
                outcome = kOutDepth;
            }
            if (outcome == kOutNoRequest || outcome == kOutDepth) {
                // (ours: the border of the reflecting surface. A pixel that was not this surface a frame ago (the plane's edge moved in, a thing in front of it moved off) has no request of its own there, and took the game's
                // own lookup for a frame: a pop along every edge of the water as the camera moves. It takes the nearest request on its own plane within eight texels instead, at a share that fades with the distance)
                const ivec2 ts = min(ivec2(uv0 * vec2(bsize)), bsize - 1);
                const vec3 to_eye_n = to_eye / max(far, 1e-6);
                const float foot_e = far * pixel_angle / max(abs(dot(n, to_eye_n)), 0.1);
                float best_e = 0.0;
                ivec2 best_te = ts;
                for (int ring = 1; ring <= 4 && best_e <= 0.0; ring++) {
                    const int rr = 2 * ring;
                    for (int dir = 0; dir < 8 && best_e <= 0.0; dir++) {
                        const ivec2 off = ivec2(dir == 0 ? 1 : dir == 1 ? -1 : dir == 2 || dir == 3 ? 0 : (dir == 4 || dir == 6 ? 1 : -1), dir == 0 || dir == 1 ? 0 : dir == 2 || dir == 4 || dir == 5 ? 1 : -1);   // (the eight directions: right, left, down, up, then the diagonals)
                        const ivec2 tt = clamp(ts + off * rr, ivec2(0), bsize - 1);
                        const vec4 b2e = texelFetch(rt_refl_buf2, tt, 0);
                        if (!(b2e.y > 0.0) || !plane_ok((vec2(tt) + 0.5) / vec2(bsize), b2e.y, p, n, far, foot_e)) continue;
                        const float xe = clamp((length(oct_decode(b2e.zw) - r) - 0.5 * min(max(rb.kind.z, 2.0 * rough * rough * rf.tune.w), 1.0)) / (0.5 * min(max(rb.kind.z, 2.0 * rough * rough * rf.tune.w), 1.0)), 0.0, 1.0);
                        const float wte = (1.0 - xe * xe * (3.0 - 2.0 * xe)) * (1.0 - 0.2 * float(ring - 1));
                        if (wte > best_e) best_e = wte, best_te = tt;
                    }
                }
                if (best_e > 0.0) {
                    weight = best_e;
                    got = texelFetch(rt_refl_buf, best_te, 0);
                    outcome = kOutSearched;
                }
            }
            if (b20.y > 0.0 && abs(b20.y - c0.w) <= 0.05 * c0.w + 0.02) {   // (the texel holds this surface's request: the search of #727's way and ours)
                vec2 uvc = uv0;
                if (rb.spare.z != 0.0) {
                    const vec3 ray = p - rf.eye.xyz;
                    const float d1 = length(ray);
                    const vec4 c1 = rb.req_view_proj * vec4(rf.eye.xyz + ray / max(d1, 1e-6) * (d1 + b20.x), 1.0);
                    const vec2 u1 = vec2(c1.x, -c1.y) / c1.w * 0.5 + 0.5;
                    if (c1.w > 0.05 && all(greaterThanEqual(u1, vec2(0.0))) && all(lessThan(u1, vec2(1.0)))) uvc = u1;
                }
                const ivec2 tc = min(ivec2(uvc * vec2(bsize)), bsize - 1);
                const int radius = int(rb.spare.y + 0.5), n_side = 2 * radius + 1, n_all = n_side * n_side;
                // (the plane's tolerance grows with the footprint a pixel has on this surface, far * pixel angle / cos: a texel two pixels off, or the same one under the upscaler's jitter, is that far along
                // a slanted surface; and the vector's with the lobe a rough surface blurs over: the normal map's texel the jitter picks is another one each frame, and within the lobe that is no change)
                const float foot = far * pixel_angle / max(abs(dot(n, to_eye / max(far, 1e-6))), 0.1);
                const float tol = min(max(rb.kind.z, 2.0 * rough * rough * rf.tune.w), 1.0);
                float best = 0.0;
                int best_i = -1;
                ivec2 best_t = tc;
                bool on_plane = false;
                for (int i = 0; i < n_all; i++) {
                    // (candidate 0 is the texel itself, then the others in order)
                    int j = i - 1;
                    if (i > 0 && j >= n_all / 2) j++;
                    const ivec2 tt = i == 0 ? tc : clamp(tc + ivec2(j % n_side - radius, j / n_side - radius), ivec2(0), bsize - 1);
                    const vec4 b2 = texelFetch(rt_refl_buf2, tt, 0);
                    if (!(b2.y > 0.0)) continue;
                    // (the surface's own texel passed the depth test: it needs no plane; the virtual position's, when it is another, and the neighbours do)
                    if (tt != t0 && !plane_ok((vec2(tt) + 0.5) / vec2(bsize), b2.y, p, n, far, foot)) continue;
                    on_plane = true;
                    const float x = clamp((length(oct_decode(b2.zw) - r) - 0.5 * tol) / (0.5 * tol), 0.0, 1.0);
                    const float wt = 1.0 - x * x * (3.0 - 2.0 * x);   // (the vector's weight: 1 up to half the tolerance, 0 at it, rt_refl_buf_policy.h vector_weight)
                    if (wt > best) best = wt, best_i = i, best_t = tt;
                    if (best >= 0.999) break;
                }
                if (best_i < 0) {
                    outcome = on_plane ? kOutVector : kOutPlane;
                } else {
                    weight = best;
                    got = texelFetch(rt_refl_buf, best_t, 0);
                    outcome = best_i > 0 ? kOutSearched : got.a > 0.0 ? kOutTook : kOutMiss;
                }
            }
        }
    }
    note(texel, outcome);
    // (the game decodes rgb * pow(a, k) * s: its own lookup decoded here, the two mixed, and handed back over s with a = 1: rt_refl_lookup.frag's last lines, with the share a lookup has
    // against the roughness's limit, and the weight of the vector)
    const float w = share * got.a * weight;
    if (w <= 0.0) return;
    const float s = rf.decode.x;
    if (!(s > 0.0)) return;
    const vec3 own = rt_refl_in_sample.rgb * pow(abs(rt_refl_in_sample.a), rf.decode.y) * s;
    rt_refl_out = vec4((own * (1.0 - w) + got.rgb * (share * weight)) / s, 1.0);
}

void main() { rt_refl_main(); }
