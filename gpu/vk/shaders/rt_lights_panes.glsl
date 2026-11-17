// The panes of the lights we make, and the relative cut and floor of a pixel's lights, for the passes that read the light grid (ours, not #727's: docs/ray-tracing.md, Lantern lights in
// the picture; rt_emitters_policy.h and rt_di_policy.h have the same arithmetic in C++, which tests/test_rt_di.py and tests/test_rt_emitters.py run). Included AFTER rt_lights.glsl, with
// RT_GRID_BINDING defined before it. A separate file so that the shaders that include rt_lights.glsl and do not read the grid (global illumination's, the reflections') are not changed.
//
// PANES. A facade's windows are one area light at the group's centroid (rt_emitters_policy.h make_pane); the shadow ray of such a light used to stop short of the centroid by the group's bounds,
// so a pixel within that distance got no ray at all. The grid's pane region (rt_light_grid.h) carries the group's real panes, up to kPatchesMax (8), each a rectangle in the group's plane:
// centre and area, half-axis u, half-axis v. An area light's record says where its panes are in the `cone` words, as bits: the first pane's number and how many. The shadow ray of
// `panes=point` goes to a point of one of them, ended kPaneFront in front of the pane's plane (so the wall, a shutter or a beam can shadow it): the pane's nearest point to the receiver
// where the pass has no accumulation (rt_pane_target_closest: the Lamps picture, the deferred way), a random pane by area and a random point of it where it has (rt_pane_target_sample:
// the path mode). The light's strength and its cosines stay the group's centroid's: only the visibility changes.
#ifndef RT_GRID_BINDING
#error "rt_lights_panes.glsl needs RT_GRID_BINDING (the light grid's buffer) defined before rt_lights.glsl"
#endif
const float kPaneFront = 0.05;       // (rt_emitters_policy.h kPaneFront)
const uint kPatchWords = 12u;        // (rt_emitters_policy.h kPatchWords)

struct RtPane {
    vec3 centre;
    float area;
    vec3 u, v;   // (the half-axes: the rectangle is centre + s u + t v, s and t from -1 to 1)
};

/// How many panes a light carries (0: none, or not an area light of ours)
uint rt_pane_count(RtLight l) { return l.type == RT_LIGHT_AREA && l.origin == RT_LIGHT_ORIGIN_EMITTER ? floatBitsToUint(l.cone.y) : 0u; }
/// The number of its first pane in the pane region
uint rt_pane_first(RtLight l) { return floatBitsToUint(l.cone.x); }

/// The pane `index` of the pane region (the grid's header word 7 is the region's first word)
RtPane rt_pane(uint index) {
    const uint w = rt_grid[7] + index * kPatchWords;
    RtPane k;
    k.centre = vec3(uintBitsToFloat(rt_grid[w]), uintBitsToFloat(rt_grid[w + 1u]), uintBitsToFloat(rt_grid[w + 2u]));
    k.area = uintBitsToFloat(rt_grid[w + 3u]);
    k.u = vec3(uintBitsToFloat(rt_grid[w + 4u]), uintBitsToFloat(rt_grid[w + 5u]), uintBitsToFloat(rt_grid[w + 6u]));
    k.v = vec3(uintBitsToFloat(rt_grid[w + 8u]), uintBitsToFloat(rt_grid[w + 9u]), uintBitsToFloat(rt_grid[w + 10u]));
    return k;
}

/// The point of a pane's rectangle nearest to p (rt_emitters_policy.h patch_closest)
vec3 rt_pane_closest(RtPane k, vec3 p) {
    const vec3 d = p - k.centre;
    const float uu = dot(k.u, k.u), vv = dot(k.v, k.v);
    const float s = uu > 1e-12 ? clamp(dot(d, k.u) / uu, -1.0, 1.0) : 0.0;
    const float t = vv > 1e-12 ? clamp(dot(d, k.v) / vv, -1.0, 1.0) : 0.0;
    return k.centre + s * k.u + t * k.v;
}

/// The end of the shadow ray of a light's panes for the receiver P: the nearest point of the nearest pane, kPaneFront in front of it (along the light's normal). false: the light carries no pane
bool rt_pane_target_closest(RtLight l, vec3 P, out vec3 target) {
    target = l.position;
    const uint n = rt_pane_count(l);
    if (n == 0u) return false;
    const uint first = rt_pane_first(l);
    float best = 1e30;
    for (uint k = 0u; k < n; k++) {
        const vec3 q = rt_pane_closest(rt_pane(first + k), P);
        const float d2 = dot(q - P, q - P);
        if (d2 < best) best = d2, target = q;
    }
    target += l.direction * kPaneFront;
    return true;
}

/// A random pane by area (xi.z in 0..1 picks, rt_emitters_policy.h patch_pick) and a random point of it (xi.x and xi.y), kPaneFront in front of it: for a pass with an accumulation or a temporal
/// filter, which averages the visibility over the frames. false: the light carries no pane
bool rt_pane_target_sample(RtLight l, vec3 xi, out vec3 target) {
    target = l.position;
    const uint n = rt_pane_count(l);
    if (n == 0u) return false;
    const uint first = rt_pane_first(l);
    float total = 0.0;
    for (uint k = 0u; k < n; k++) total += max(rt_pane(first + k).area, 1e-6);
    float run = 0.0;
    uint pick = n - 1u;
    for (uint k = 0u; k < n; k++) {
        run += max(rt_pane(first + k).area, 1e-6);
        if (xi.z * total < run) {
            pick = k;
            break;
        }
    }
    const RtPane p = rt_pane(first + pick);
    target = p.centre + (2.0 * xi.x - 1.0) * p.u + (2.0 * xi.y - 1.0) * p.v + l.direction * kPaneFront;
    return true;
}

// ---- the relative cut and the floor of a pixel's lights (rt_di_policy.h traces, floored, cut_sum: the deferred way, rt_di_def.comp, has the same written inline) -----------------------------
// For a pixel every light of its cell gets a weight, the luminance of what it would add unshadowed; only the lights that weigh at least `cut` times the sum trace, and the heaviest always; the
// lights left out are added times the traced lights' weighted mean visibility; and a pixel whose whole unshadowed sum is under `floor` times its own colour's luminance takes nothing and traces
// nothing. cut 0 and floor 0 are every light traced and no floor.
float rt_light_luma(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
/// A light's weight at a pixel: the luminance of albedo * diffuse + highlights * specular (the unshadowed terms, to be times the picture's scale)
float rt_light_weight(vec3 albedo, vec3 diffuse, float highlights, vec3 specular) { return rt_light_luma(albedo * diffuse + highlights * specular); }
/// Whether a light of weight w traces (wsum: all the pixel's lights' weights; heaviest: it is the heaviest of them)
bool rt_light_traces(float w, float wsum, float cut, bool heaviest) { return cut <= 0.0 || heaviest || w >= cut * wsum; }
/// Whether the floor takes the pixel (scale: the term's scale, rt_di_policy.h kInjectScale; own_luma: the luminance of the pixel's own colour)
bool rt_light_floored(float scale, float wsum, float own_luma, float floor_value) { return floor_value > 0.0 && scale * wsum < floor_value * own_luma; }
/// The visibility the lights left out take: the traced lights' mean weighted by their weights (wvis: the sum of weight * visibility, wtraced: the sum of the weights)
float rt_light_left_visibility(float wvis, float wtraced) { return wtraced > 0.0 ? wvis / wtraced : 1.0; }
