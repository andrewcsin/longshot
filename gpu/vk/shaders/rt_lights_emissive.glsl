// The emissive triangles of the lights we make, for the path mode to aim a ray at (ours, not #727's: rt_emissive.h has the layout and the C++ of this arithmetic, docs/ray-tracing.md, Emission and
// openings, Emissive triangles). Included AFTER rt_lights.glsl and rt_lights_panes.glsl, with RT_GRID_BINDING defined before rt_lights.glsl: the region is in the light grid's buffer, after the
// pane region, so nothing more is bound. A light is the grid's light number i (rt_grid_light(i)): its emissive record has the same number.
//
//   uint  rt_emissive_lights()                  how many lights the region has records for (0: none yet)
//   RtEmissive rt_emissive(uint light)          the record of the grid's light `light`
//   uint  rt_emissive_cell_count(uvec2 cell)    the lights worth a ray in a grid cell (cell = rt_grid_cell(P)): at most 8, ON, with triangles, not wholly behind a pane, the heaviest first
//   uint  rt_emissive_cell_light(uvec2 cell, uint k)   the grid's light number of the k-th of them (draw among 0 .. count - 1: a few uniform draws find the lights that matter)
//   bool  rt_emissive_slot_sampled(uint slot)   "this surface is sampled directly": a diffuse bounce that lands on a surface of this material slot must not add its emission again
//   bool  rt_emissive_sample(light, xi, point, normal, area, em)   a point of the light's real triangles, uniform by area; pdf of the point 1 / area
//   float rt_emissive_target(em, emission, P, N, cut)              how much a receiver (P, N) wants this light, for choosing one among a cell's; 0 under `cut`
//
// What a point of the surface radiates: ONE value a surface. For a record with kHasSlot (every surface: a window, a glass, a pane, a glow family's) the slot's emission record (materials.m[4096 + slot]),
// the value the pixel and a hit use too; kEstimate says the record is an estimate (the folded colour times the pane share, not a texture's mean). A lantern is one emitter, its glass, whose record has the
// bulb's power in it. A surface with no record is not in the list. Only a bulb (kBulb: the game's own drawn colour, honest at the hour it is drawn, not capped) and a flame (kBulb and kEstimate) have no
// slot, and radiate em.emission.
#ifndef RT_GRID_BINDING
#error "rt_lights_emissive.glsl needs RT_GRID_BINDING (the light grid's buffer) defined before rt_lights.glsl"
#endif
const uint kEmissivePaneLight = 96u;   // (rt_light_grid.h kPaneLightWords: kPatchesMax * kPatchWords)
const uint kEmissiveHead = 16u, kEmissiveSlotWords = 128u, kEmissiveLightWords = 16u, kEmissiveTriWords = 12u;
const uint kEmissiveNoSlot = 0xffffffffu;
const uint kEmissiveOneSided = 1u, kEmissiveHasSlot = 2u, kEmissiveGuess = 4u, kEmissiveEstimate = 4u, kEmissiveBulb = 8u, kEmissiveClosed = 16u, kEmissiveTwoSided = 32u, kEmissiveBothFaces = 64u, kEmissiveHasSky = 128u, kEmissiveSunPasses = 256u;   // (rt_emissive.h Flags; SunPasses, ours: the pane's opening lets the sun's ray pass, the far-face term keeps no sun)

struct RtEmissive {
    uint first, count, slot, flags;   // (the first triangle's number, how many, the material slot or kEmissiveNoSlot, the flags)
    vec3 emission;                    // (see above)
    float area;                       // (the triangles' area, square metres)
    vec3 centre;                      // (area-weighted)
    float radius;                     // (the bounds' radius round the centre)
    vec3 normal;                      // (the mean outward normal, unit; zero for a closed object)
    uint kind;                        // (0 bulb, 1 pane, 2 glass, 3 window)
};

/// The region's first word: the pane region's first word (header word 7) plus a pane region's size, the capacity being (header word 4 - 8) / 20. 0: the grid is not built
uint rt_emissive_base() {
    if (rt_grid[0] == 0u || rt_grid[4] <= 8u || rt_grid[7] == 0u) return 0u;
    return rt_grid[7] + ((rt_grid[4] - 8u) / 20u) * kEmissivePaneLight;
}
/// The share of what arrives on a window's other face that it lets through (the control file's `windowshare=`, a choice: a pane is not clear glass: its panes, its frame, its dirt; default 0.5), written by the host
/// in the region's header word 10
float rt_emissive_window_share() {
    const uint e = rt_emissive_base();
    return e == 0u ? 0.5 : (rt_grid[e + 10u] == 0u ? 0.5 : uintBitsToFloat(rt_grid[e + 10u]));
}
/// The flames' own strength (the control file's `flamegain=`, default 1), written by the host in the region's header word 11: a flame's record times it, beside the glow strength
float rt_emissive_flame_gain() {
    const uint e = rt_emissive_base();
    return e == 0u ? 1.0 : (rt_grid[e + 11u] == 0u ? 1.0 : uintBitsToFloat(rt_grid[e + 11u]));
}
uint rt_emissive_lights() {
    const uint e = rt_emissive_base();
    return e == 0u ? 0u : rt_grid[e];
}
bool rt_emissive_slot_sampled(uint slot) {
    const uint e = rt_emissive_base();
    if (e == 0u || slot >= kEmissiveSlotWords * 32u) return false;
    return ((rt_grid[e + kEmissiveHead + slot / 32u] >> (slot % 32u)) & 1u) != 0u;
}
/// The cell lists (rt_emissive.h, header word 8): the list of the cell `cell` (rt_grid_cell's result: x the first word of its indices in the grid's index list, y how many) is in the region at word 8's
/// value + (x - the index list's first word); its first word has the count in the high 16 bits and the first light in the low 16
uint rt_emissive_cell_count(uvec2 cell) {
    const uint e = rt_emissive_base();
    if (e == 0u || cell.y == 0u || rt_grid[e + 9u] == 0u) return 0u;
    return rt_grid[e + rt_grid[e + 8u] + (cell.x - rt_grid[5])] >> 16;
}
uint rt_emissive_cell_light(uvec2 cell, uint k) {
    const uint e = rt_emissive_base();
    const uint w = rt_grid[e + rt_grid[e + 8u] + (cell.x - rt_grid[5]) + k];
    return k == 0u ? (w & 0xffffu) : w;
}
RtEmissive rt_emissive(uint light) {
    RtEmissive r;
    r.first = 0u, r.count = 0u, r.slot = kEmissiveNoSlot, r.flags = 0u, r.emission = vec3(0.0), r.area = 0.0, r.centre = vec3(0.0), r.radius = 0.0, r.normal = vec3(0.0), r.kind = 0u;
    const uint e = rt_emissive_base();
    if (e == 0u || light >= rt_grid[e]) return r;
    const uint w = e + rt_grid[e + 3u] + light * kEmissiveLightWords;
    r.first = rt_grid[w], r.count = rt_grid[w + 1u], r.slot = rt_grid[w + 2u], r.flags = rt_grid[w + 3u];
    r.emission = vec3(uintBitsToFloat(rt_grid[w + 4u]), uintBitsToFloat(rt_grid[w + 5u]), uintBitsToFloat(rt_grid[w + 6u]));
    r.area = uintBitsToFloat(rt_grid[w + 7u]);
    r.centre = vec3(uintBitsToFloat(rt_grid[w + 8u]), uintBitsToFloat(rt_grid[w + 9u]), uintBitsToFloat(rt_grid[w + 10u]));
    r.radius = uintBitsToFloat(rt_grid[w + 11u]);
    r.normal = vec3(uintBitsToFloat(rt_grid[w + 12u]), uintBitsToFloat(rt_grid[w + 13u]), uintBitsToFloat(rt_grid[w + 14u]));
    r.kind = rt_grid[w + 15u];
    return r;
}

/// A point of the light's real triangles, uniform by area (an alias table: xi.x picks an entry, xi.y the coin, xi.zw the point in the triangle by the square-root mapping): the point, the triangle's
/// geometric normal (out of the surface by the draw's winding), the light's total area (the pdf of the point is 1 / area), and the record. false: the light has no triangle (a withheld draw, none read)
bool rt_emissive_sample(uint light, vec4 xi, out vec3 point, out vec3 normal, out float area, out RtEmissive em) {
    point = vec3(0.0), normal = vec3(0.0), area = 0.0;
    em = rt_emissive(light);
    if (em.count == 0u) return false;
    const uint e = rt_emissive_base();
    const uint tris = e + rt_grid[e + 4u];
    const uint k = min(uint(xi.x * float(em.count)), em.count - 1u);
    const uint wk = tris + (em.first + k) * kEmissiveTriWords;
    const uint pick = xi.y < uintBitsToFloat(rt_grid[wk + 7u]) ? k : rt_grid[wk + 11u];
    const uint w = tris + (em.first + pick) * kEmissiveTriWords;
    const vec3 v0 = vec3(uintBitsToFloat(rt_grid[w]), uintBitsToFloat(rt_grid[w + 1u]), uintBitsToFloat(rt_grid[w + 2u]));
    const vec3 v1 = vec3(uintBitsToFloat(rt_grid[w + 4u]), uintBitsToFloat(rt_grid[w + 5u]), uintBitsToFloat(rt_grid[w + 6u]));
    const vec3 v2 = vec3(uintBitsToFloat(rt_grid[w + 8u]), uintBitsToFloat(rt_grid[w + 9u]), uintBitsToFloat(rt_grid[w + 10u]));
    const float r = sqrt(xi.z), u = 1.0 - r, t3 = xi.w * r, t2 = r - t3;
    point = u * v0 + t2 * v1 + t3 * v2;
    const vec3 c = cross(v1 - v0, v2 - v0);
    const float l = length(c);
    normal = l > 0.0 ? c / l : vec3(0.0);
    area = em.area;
    return true;
}

/// The largest cosine between a direction N and the directions from a point to the points of a sphere whose centre makes the angle with cosine `a` to N and whose half angle has the sine `s` (the radius over the
/// distance): 1 when N lies inside the cone, else cos(angle - half angle). The cosines of a large light (a group of windows of 12.8 m2 and more) are taken over its extent, not at its centre
float rt_emissive_cos_bound(float a, float s) {
    const float ch = sqrt(max(1.0 - s * s, 0.0));
    return a >= ch ? 1.0 : a * ch + sqrt(max(1.0 - a * a, 0.0)) * s;
}

/// How much a receiver at P with normal N wants this light, for choosing one among the lights of its grid cell (resampled importance sampling, as rt_pt's reservoir does): the luminance of what it
/// radiates (`emission`: the slot's value or em.emission) times its area, over the squared distance to its centre plus its area (the near field bounded as the grid's area light is), times the receive
/// cosine and, for a one-sided pane, the emitter's, **both bounded over the light's extent** (rt_emissive_cos_bound: a light half behind the receiver's horizon or the pane's plane still counts for the
/// part that does not; the centre's cosines gave it 0). 0 under `cut` (a share of the scene's light now: the listing rule that replaces a range: a light that gives less than this is not worth a ray). The
/// grid's ranges stay as a bound for which cells list a light, not as its reach
float rt_emissive_target(RtEmissive em, vec3 emission, vec3 P, vec3 N, float cut) {
    const vec3 d = em.centre - P;
    const float d2 = dot(d, d);
    const float dist = sqrt(max(d2, 1e-8));
    const vec3 L = d / dist;
    const float s = min(em.radius / max(dist, 1e-4), 1.0);
    const bool inside = dist <= em.radius;
    const float cos_r = inside ? 1.0 : rt_emissive_cos_bound(dot(N, L), s);
    const bool two_sided = (em.flags & (kEmissiveClosed | kEmissiveTwoSided | kEmissiveBothFaces)) != 0u || dot(em.normal, em.normal) < 0.5;
    const float cos_e = two_sided || inside ? 1.0 : rt_emissive_cos_bound(dot(em.normal, -L), s);
    const float t = dot(emission, vec3(0.2126, 0.7152, 0.0722)) * em.area * cos_r * cos_e / (d2 + em.area);
    return t >= cut ? t : 0.0;
}

/// The cosine at the emitter for a sampled point of a light with these `flags`: **1 for a flame's quad (kEmissiveTwoSided)**: a thin sheet that stands for a volume radiates to both sides with no cosine, at the
/// radiance the sprite shows face on, so a sprite that faces the camera does not light the room as a flat panel that faces the camera, and one seen edge on does not go dark; for any other light the cosine by
/// its sign (rt_emissive_cos_e). The one function the direction rule lives in
float rt_emissive_cos_emit(uint flags, vec3 np, vec3 Lv) {
    if ((flags & kEmissiveBothFaces) != 0u) return abs(dot(np, Lv));   // (a glass pane: either face radiates, with its cosine)
    return (flags & kEmissiveTwoSided) != 0u ? 1.0 : max(dot(np, -Lv), 0.0);
}

/// The cosine at the emitter for a sampled point whose triangle has the outward normal `np` (rt_emissive_sample's), seen from a receiver along the unit direction `Lv` (receiver to point): **0 for a back
/// face, closed emitter or pane alike** (the sign, not the absolute value: a closed glass's far side is no light and its ray would have to cross the object), so the shadow ray is not cast
float rt_emissive_cos_e(vec3 np, vec3 Lv) {
    return max(dot(np, -Lv), 0.0);
}

/// Whether the light of material slot `slot` is among the candidates of the grid cell `cell`: a diffuse bounce that lands on a surface of that slot may skip its emission ("sampled directly") only
/// if the vertex before it, in this cell, could have drawn that light; else the hit counts. (rt_emissive_slot_sampled is the scene-wide bit: a bound, not the rule)
bool rt_emissive_cell_samples_slot(uvec2 cell, uint slot) {
    const uint n = rt_emissive_cell_count(cell);
    for (uint k = 0u; k < n; k++)
        if (rt_emissive(rt_emissive_cell_light(cell, k)).slot == slot) return true;
    return false;
}
