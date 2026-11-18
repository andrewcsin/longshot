// The game's fog volume for the mode's secondary rays (ours, not #727's; docs/ray-tracing.md, The fog volume). Included by rt_pt.comp after the PtFrame block and the counters, with the store bound.
//
// What the game has: the fog's composite (program 1a7482c0ec9991ea) takes, for the eye's ray to a surface at linear depth d, two 3D textures of the camera's frustum, each CUMULATIVE from the eye to the depth:
//     colour = scene * exp2(-tau(d)) + I(d)       tau = tex28(u * c4[384], v * c4[385], slice(d)) * min(d / c4[380], 1)   (rgb, base 2: the optical depth)
//                                                 I   = tex20(same) * min(d / c4[380], 1)                                  (rgb: the in-scatter that arrives at the eye, already attenuated on its way)
//     slice(d) = ((log2(clamp(d, c4[380], c4[381])) - log2 c4[380]) / (log2 c4[381] - log2 c4[380])) ^ (1 / c4[382]) * c4[386]
// A ray from a surface in another direction cannot read a cumulative value; rt_volume_fill.comp turns the two textures into LOCAL densities per metre (the difference of the cumulative values over a cell's depth
// along the view ray, over its length; the in-scatter times exp2(tau) to take the attenuation toward the eye out again) and keeps them in a world-space store of three toroidal clip-map levels (64^3 cells, a
// cell of vol_cell, 4 and 16 times it), a cell's last value kept while it is outside the frustum. THE APPROXIMATION: the in-scatter is the game's, for light scattered toward the EYE (its phase function is for the
// eye's direction); a ray in another direction gathers it as an isotropic source. The eye's own segment stays the composite's: only segments from a path vertex on gather and attenuate.
//
//   rt_volume_march(from, dir, len, salt, T, S)   T: the rays' transmittance over the segment (rgb), S: the in-scatter that arrives at `from` (picture units); the ray's far end is held to the volume's far plane
#ifndef RT_VOLUME_BINDING
#error "rt_volume.glsl needs RT_VOLUME_BINDING (the store's sampler3D) defined before it"
#endif
layout(binding = RT_VOLUME_BINDING) uniform sampler3D vol_store;   // (rgba16f, 64 x 64 x 192: rgb the in-scatter per metre, a the extinction per metre, base 2; the sign bit of a: the cell is from an earlier frame)
shared uint s_vol[8];

/// The level whose window holds the place (the inner 30 of a level's 32 cells each way of the camera's snapped cell), -1 where none does
int rt_volume_level(vec3 x, out float cell) {
    cell = pt.vol0.z;
    for (int l = 0; l < 3; l++) {
        const vec3 d = abs(x - pt.eye.xyz);
        if (max(d.x, max(d.y, d.z)) < 30.0 * cell) return l;
        cell *= 4.0;
    }
    return -1;
}
/// The store's texel at a place: rgb the in-scatter per metre, a the extinction per metre; .w of the result is 1 for a cell the frustum gave this frame, 0.5 one kept from before, 0 outside the store
vec4 rt_volume_at(vec3 x, out vec4 raw) {
    float cell;
    const int l = rt_volume_level(x, cell);
    raw = vec4(0.0);
    if (l < 0) return vec4(0.0);
    const ivec3 c = ivec3(floor(x / cell));
    raw = texelFetch(vol_store, ivec3(c.x & 63, c.y & 63, l * 64 + (c.z & 63)), 0);
    return raw;
}
void rt_volume_march(vec3 from, vec3 dir, float len, uint salt, out vec3 T, out vec3 S) {
    T = vec3(1.0), S = vec3(0.0);
    len = min(len, min(pt.vol1.x, 96.0));   // (an escaping ray's march is held to 96 m: the fog's far plane is 200 to 500)
    if (pt.vol0.x < 0.5 || !(len > 0.0)) return;
    // (the steps the segment is worth: one for each two cells of the finest level it crosses, at most volsteps; at full size (the indirect light traced for every pixel) half of those: the march rides on every ray)
    int steps = clamp(int(ceil(len / (2.0 * pt.vol0.z))), 1, clamp(int(pt.vol0.y), 1, 16));
    if (pt.scaled.x <= 1) steps = max(1, (steps + 1) / 2);
    const float ds = len / float(steps);
    const float jitter = fract(sin(dot(from.xz + vec2(float(salt)), vec2(12.9898, 78.233))) * 43758.5453);   // (a dither for the steps' place: the denoiser and the accumulation even it out)
    atomicAdd(s_vol[0], 1u);
    vec3 gathered_fresh = vec3(0.0), gathered_old = vec3(0.0);
    for (int i = 0; i < steps; i++) {
        const vec3 x = from + dir * (ds * (float(i) + jitter));
        vec4 raw;
        rt_volume_at(x, raw);
        float cell;
        if (rt_volume_level(x, cell) < 0) {
            atomicAdd(s_vol[3], 1u);
            continue;
        }
        const bool stale = (floatBitsToUint(raw.a) >> 31) != 0u;
        atomicAdd(s_vol[stale ? 2 : 1], 1u);
        const float kappa = abs(raw.a);
        const vec3 iota = raw.rgb;
        const float seg = kappa * ds * 0.6931472;
        const float lit = seg > 1e-4 ? (1.0 - exp(-seg)) / (kappa * 0.6931472) : ds;   // (the integral of exp2(-kappa x) over the step: the in-scatter of a step that attenuates itself)
        const vec3 add = T * iota * lit;
        S += add;
        if (stale) gathered_old += add; else gathered_fresh += add;
        T *= exp2(-kappa * ds);
    }
    atomicAdd(s_vol[4], uint(min(dot(gathered_fresh, vec3(0.2126, 0.7152, 0.0722)), 4.0) * 1024.0));
    atomicAdd(s_vol[5], uint(min(dot(gathered_old, vec3(0.2126, 0.7152, 0.0722)), 4.0) * 1024.0));
}
/// The transmittance (its mean over the channels) of a shadow ray's segment, under volume=2
float rt_volume_transmit(vec3 from, vec3 to) {
    if (pt.vol0.x < 1.5) return 1.0;
    const vec3 d = to - from;
    const float len = length(d);
    if (!(len > 0.001)) return 1.0;
    vec3 T, S;
    rt_volume_march(from, d / len, len, 77u, T, S);
    const float t = dot(T, vec3(1.0 / 3.0));
    atomicAdd(s_vol[6], 1u), atomicAdd(s_vol[7], uint(clamp(t, 0.0, 1.0) * 1024.0));
    return t;
}
