// The game's local lights (lamps, torches, the fairy) for the ray tracing passes: vk_rt_lights.cpp's buffer, as rt::lights() hands it
// over. Included by a compute shader (glslang: GL_GOOGLE_include_directive) that binds it to RT_LIGHTS_SET / RT_LIGHTS_BINDING (define
// them before the include; 0 and 0 here when they are not). The records are rt_lights_policy.h's GpuLight, 80 bytes each. The meaning of
// the words was read from the game's lit fragment programs (work/rt/research/lit-shader-lamps.md); the arithmetic below is
// rt_lights_policy.h's attenuation() and the functions after it, written the same way (tests/test_rt_lights.py checks the C++ one on numbers;
// this GLSL has not been compiled or run at the time of writing).
#ifndef RT_LIGHTS_SET
#define RT_LIGHTS_SET 0
#endif
#ifndef RT_LIGHTS_BINDING
#define RT_LIGHTS_BINDING 0
#endif

// (the game's units, world space as the frame's view has it)
const uint RT_LIGHT_POINT = 0u;     // (type: a point light)
const uint RT_LIGHT_SPOT = 1u;      // (a spot: the direction, cones, exponent and near fade are its)
const uint RT_LIGHT_SPHERE = 2u;    // (inv_radius is its)
const uint RT_LIGHT_AREA = 200u;    // (ours, never in the game's list: a one-sided area emitter, rt_emitters_policy.h: direction its outward normal, quad.x its area, colour its radiance)
const uint RT_LIGHT_VOLUME = 100u;  // (100 and up: the fairy (100) and volume lights; the model is not determined, see rt_light_attenuation)

const uint RT_LIGHT_ORIGIN_GAME = 0u;
const uint RT_LIGHT_ORIGIN_EMITTER = 1u;

struct RtLight {
    vec3 position;
    float inv_range;   // (one over the range: the record's word 7; the window is clamp(1 - (d * inv_range)^4)^2)
    vec3 colour;
    uint type;
    vec3 direction;    // (a spot: the record's direction, light to scene, as the game uses it; zero for the other types)
    float exponent;    // (a spot: the penumbra's exponent)
    vec3 quad;         // (a point or a spot: the denominator quad.x + quad.y * d + quad.z * d * d)
    float near_fade;   // (a spot or a volume type: the near fade distance; 0: none)
    vec2 cone;         // (a spot: the inner and the outer cone's cosines)
    float inv_radius;  // (a sphere: one over its radius)
    uint origin;       // (RT_LIGHT_ORIGIN_GAME: a record of the game's list; RT_LIGHT_ORIGIN_EMITTER: a light of ours, a sphere: rt_emitters_policy.h)
};

layout(std430, set = RT_LIGHTS_SET, binding = RT_LIGHTS_BINDING) readonly buffer RtLights {
    uvec4 rt_lights_head;   // (x: how many records follow, 64 at most; yzw: zero)
    RtLight rt_lights[];
};

// The attenuation the lamp's colour is multiplied with, at distance d from it; cone_cos: the cosine between l.direction and the way from the
// lamp to the point (only a spot reads it). Point and spot: high confidence (what the game's program computes). Sphere: the attenuation
// only, the game's horizon term and its light moved to the sphere's closest point (they use the view vector) are not carried. 100 and
// up: one of three models the game picks through a table of run-time constants (not determined which type picks which); this is the
// point-like one, 1 / (1 + max(d - near_fade, 0.001)^2), also used for the two volume models, which is a guess for them.
// The denominator is held at 1e-6 or more (the game divides as it is)
float rt_light_attenuation(RtLight l, float d, float cone_cos) {
    float x = d * l.inv_range;
    float win = clamp(1.0 - x * x * x * x, 0.0, 1.0);
    win *= win;
    if (l.type == RT_LIGHT_POINT || l.type == RT_LIGHT_SPOT) {
        float a = win / max(l.quad.x + l.quad.y * d + l.quad.z * d * d, 1e-6);
        if (l.type == RT_LIGHT_POINT) return a;
        if (l.near_fade != 0.0) {
            float n = clamp(d / l.near_fade, 0.0, 1.0);
            float n2 = n * n;
            a *= n2 * n2 * n2 * (7.0 - 6.0 * n);
        }
        // (1 inside the inner cone, ((cos - outer) / (inner - outer))^exponent between the cones, 0 outside the outer one)
        if (!(cone_cos >= l.cone.y)) return 0.0;
        if (cone_cos > l.cone.x) return a;
        float span = l.cone.x - l.cone.y;
        if (!(span > 0.0)) return a;
        float t = min((cone_cos - l.cone.y) / span, 1.0);
        return t > 0.0 ? a * pow(t, l.exponent) : 0.0;
    }
    if (l.type == RT_LIGHT_SPHERE) {
        float m = max(d * l.inv_radius, 1.0);
        return win / (m * m);
    }
    if (l.type == RT_LIGHT_AREA) {
        // (L A cos(theta_e) / (d^2 + A): inverse-square beyond a few times its size, the near field bounded, nothing behind the pane; rt_lights_policy.h attenuation)
        float area = l.quad.x;
        return cone_cos > 0.0 && area > 0.0 ? win * cone_cos * area / (d * d + area) : 0.0;
    }
    if (l.type >= RT_LIGHT_VOLUME) {
        float e = max(d - l.near_fade, 0.001);
        return win / (1.0 + e * e);
    }
    return 0.0;
}

// The lamp's light at `position`: its colour times the attenuation (the game's units: the same as the sun's colour, nothing rescales
// them), and the unit vector from the point to the lamp in to_light (zero at the lamp's own place). A path tracer takes the radiance and
// the direction and applies its own BRDF; the game's light mask is not applied (use traced visibility)
vec3 rt_light_incident(RtLight l, vec3 position, out vec3 to_light) {
    vec3 v = l.position - position;
    float d = length(v);
    to_light = d > 0.0 ? v / d : vec3(0.0);
    return l.colour * rt_light_attenuation(l, d, -dot(l.direction, to_light));
}

// The game's diffuse light from one lamp at a point of normal `normal` (unit length): colour * attenuation * max(N . L, 0) / pi. Multiply
// with the surface's albedo for the game's diffuse term for the lamp (without the light mask, and without a sphere's horizon term).
// Add the lamps' terms; a lamp that is shadowed at the point is multiplied with its visibility by the caller
vec3 rt_light_radiance(RtLight l, vec3 position, vec3 normal) {
    vec3 to_light;
    vec3 incident = rt_light_incident(l, position, to_light);
    return incident * (max(dot(normal, to_light), 0.0) * 0.31830988618);
}

// ---- the light grid of the lights we make (ours, not #727's: rt_light_grid.h has the layout and the C++ of this arithmetic, docs/ray-tracing.md, Light grid) ------------------------------
// Defined only where the pass binds the grid's buffer (define RT_GRID_BINDING before the include). Which lights reach a surface depends on where the surface is: a pixel finds the cell
// of its world position, walks that cell's lights, and adds the game's global list (rt_lights, above). The words: 0 the table's size (buckets, a power of 2; 0: no grid), 1 the light
// count, 2 the index count, 3 the cell size (a float's bits), 4 the table's first word, 5 the index list's first word, 6 the most probes a look-up takes; the lights from word 8, 20 words
// each (RtLight's layout); a bucket is 4 words: cx & 0xffff | (cy & 0xffff) << 16, cz & 0xffff | 0x10000, the first index, the count.
#ifdef RT_GRID_BINDING
layout(std430, set = RT_LIGHTS_SET, binding = RT_GRID_BINDING) readonly buffer RtGrid { uint rt_grid[]; };

uint rt_grid_count() { return rt_grid[1]; }

/// The lights' record i (the grid's numbers)
RtLight rt_grid_light(uint i) {
    const uint w = 8u + i * 20u;
    RtLight l;
    l.position = vec3(uintBitsToFloat(rt_grid[w]), uintBitsToFloat(rt_grid[w + 1u]), uintBitsToFloat(rt_grid[w + 2u]));
    l.inv_range = uintBitsToFloat(rt_grid[w + 3u]);
    l.colour = vec3(uintBitsToFloat(rt_grid[w + 4u]), uintBitsToFloat(rt_grid[w + 5u]), uintBitsToFloat(rt_grid[w + 6u]));
    l.type = rt_grid[w + 7u];
    l.direction = vec3(uintBitsToFloat(rt_grid[w + 8u]), uintBitsToFloat(rt_grid[w + 9u]), uintBitsToFloat(rt_grid[w + 10u]));
    l.exponent = uintBitsToFloat(rt_grid[w + 11u]);
    l.quad = vec3(uintBitsToFloat(rt_grid[w + 12u]), uintBitsToFloat(rt_grid[w + 13u]), uintBitsToFloat(rt_grid[w + 14u]));
    l.near_fade = uintBitsToFloat(rt_grid[w + 15u]);
    l.cone = vec2(uintBitsToFloat(rt_grid[w + 16u]), uintBitsToFloat(rt_grid[w + 17u]));
    l.inv_radius = uintBitsToFloat(rt_grid[w + 18u]);
    l.origin = rt_grid[w + 19u];
    return l;
}

/// rt_light_grid.h hash_cell: the same wrapping 32-bit arithmetic
uint rt_grid_hash(ivec3 c) {
    uint h = uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(c.z) * 83492791u;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    return h;
}

/// The lights of the cell holding the world position p: x the first word of its indices in rt_grid, y how many (0: none). rt_light_grid.h find()
uvec2 rt_grid_cell(vec3 p) {
    const uint size = rt_grid[0];
    if (size == 0u) return uvec2(0u);
    const float inv_cell = 1.0 / uintBitsToFloat(rt_grid[3]);
    const ivec3 c = ivec3(floor(p * inv_cell));
    const uint lo = (uint(c.x) & 0xffffu) | (uint(c.y) & 0xffffu) << 16;
    const uint hi = (uint(c.z) & 0xffffu) | 0x10000u;
    uint at = rt_grid_hash(c) & (size - 1u);
    for (uint probe = 0u; probe < rt_grid[6]; probe++) {
        const uint b = rt_grid[4] + at * 4u;
        if (rt_grid[b + 1u] == 0u) return uvec2(0u);
        if (rt_grid[b] == lo && rt_grid[b + 1u] == hi) return uvec2(rt_grid[5] + rt_grid[b + 2u], rt_grid[b + 3u]);
        at = (at + 1u) & (size - 1u);
    }
    return uvec2(0u);
}
#endif
