// (ours, not #727's) Global illumination's hit (rt_gi_trace.comp, -DGIHIT; vk_rt_gi_hit.cpp, docs/ray-tracing.md, Bounce light: the hit's colour and our lights): what a ray of rt_gi_trace.comp that ends
// on the top level at a place the frame before did not show and the camera has no memory of takes in place of its guess: the game's own base colour at the hit (rt_refl_buf_hit.glsl, the reflection buffer's
// include, unchanged: the records of vk_rt_hitrec.cpp and the bindless table) where the instance has a record, else the instance's mean albedo as before; and the light grid's lights at the hit
// (rt_lights.glsl; as rt_di_def.comp walks them), the heaviest of the cell given a shadow ray, the rest left out: a lantern's light then bounces. GI traces one ray a half-size pixel and filters, so
// the default is one shadow ray a hit (RX_VK_RT_GI_HITRAYS); the rays that need this are the few that end off the screen and out of the cache's memory.
// The including shader declares before this file: hx (HitExtra: hit.x the colour 0 off, 1 on, 2 on without the one-texture guess; hit.y the most ops of a residual; hit.z the texture's level bias; hit.w the
// table's slots; lights.x 1 = the lights; lights.y the shadow rays; lights.z the scale to the picture's units; lights.w 1 on a frame that counts; bias, stop, misc.x: the lamp shadows' ray rules,
// vk_rt_show.h LampRules), gi_counts (a buffer of 16 uints), the top level `tlas`, RAYS' flags (GI_RAYS) and rt_lights.glsl and rt_refl_buf_hit.glsl.
// Locals: this file's own arrays are 4 floats and 4 uints. rt_refl_buf_hit.glsl's recipe is the large part (a residual's 128 registers, 24 samples), whose cost the reflection pass measured at about 2.5 ms
// at 457,000 rays; here it is run only for the hits above, and -DGIHIT_LITE leaves it out (the one texture, the cards and the ground only: the compiler drops the recipe code nothing calls).

const float kGiInvPi = 0.31830988618;
const float kGiEmitterMargin = 0.1;   // (rt_show_policy.h kEmitterShadowMargin)

/// rt_show_policy.h lamp_shown (no fairy: the game's lamps are not here)
bool gi_lamp_shown(uint type) { return type <= RT_LIGHT_SPHERE || type == RT_LIGHT_AREA; }

/// 1 when nothing stands between the place and the lamp: rt_di_def.comp's lamp_visible, the Lamps picture's ray
float gi_lamp_visible(vec3 from, vec3 to, float stop_x) {
    const vec3 d = to - from;
    const float len = length(d);
    if (!(len > 0.001) || !(len < 100000.0)) return 1.0;
    const vec3 dir = d / len;
    const float start = min(hx.bias.x + hx.bias.y * distance(from, fb.eye.xyz) + hx.bias.z * len, hx.bias.w);
    const float end = min(len - stop_x - hx.stop.y * len, hx.stop.z);
    if (!(end > start)) return 1.0;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, tlas, GI_RAYS | gl_RayFlagsTerminateOnFirstHitEXT, hx.misc.x, from, start, dir, end);
    RT_PROCEED(q);
    return rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT ? 0.0 : 1.0;
}

/// The grid's lights at a place, the light a surface facing `face` there takes in, in the picture's units, without the albedo: for each light of the cell that reaches it (N.L > 0) the heaviest
/// hx.lights.y (at most 4) get a shadow ray; the sum is rt_di_def.comp's diffuse term, incident * (N.L / pi) * visibility, times kInjectScale. `rays`: shadow rays cast; `found`: a light reached it
vec3 gi_hit_lights(vec3 at, vec3 face, out uint rays, out bool found) {
    rays = 0u, found = false;
    const uvec2 cell = rt_grid_cell(at);
    const int most = clamp(int(hx.lights.y), 0, 4);
    if (cell.y == 0u || most == 0) return vec3(0.0);
    float top_w[4] = float[4](0.0, 0.0, 0.0, 0.0);
    uint top_i[4] = uint[4](0u, 0u, 0u, 0u);
    int n_top = 0;
    for (uint j = 0u; j < min(cell.y, 32u); j++) {
        const uint li = rt_grid[cell.x + j];
        const RtLight l = rt_grid_light(li);
        if (!gi_lamp_shown(l.type)) continue;
        vec3 to_light;
        const vec3 inc = rt_light_incident(l, at, to_light);
        const float n_dot_l = dot(face, to_light);
        if (!(n_dot_l > 0.0) || dot(inc, inc) <= 0.0) continue;
        const float w = dot(inc, vec3(1.0 / 3.0)) * n_dot_l;
        if (n_top == most && w <= top_w[most - 1]) continue;
        int pos = n_top < most ? n_top++ : most - 1;
        while (pos > 0 && top_w[pos - 1] < w) top_w[pos] = top_w[pos - 1], top_i[pos] = top_i[pos - 1], pos--;
        top_w[pos] = w, top_i[pos] = li;
    }
    vec3 sum = vec3(0.0);
    for (int a = 0; a < n_top; a++) {
        const RtLight l = rt_grid_light(top_i[a]);
        vec3 to_light;
        const vec3 inc = rt_light_incident(l, at, to_light);
        const bool ours = l.origin == RT_LIGHT_ORIGIN_EMITTER;
        const float stop_x = ours && l.inv_radius > 0.0 ? max(hx.stop.x, max(1.0 / l.inv_radius, l.quad.y) + kGiEmitterMargin) : hx.stop.x;   // (rt_show_policy.h emitter_stop)
        const float vis = gi_lamp_visible(at + face * 0.01, l.position, stop_x);
        rays++;
        sum += inc * (dot(face, to_light) * kGiInvPi) * vis;
    }
    found = n_top > 0;
    return sum * hx.lights.z;
}

#ifdef GIHIT_LITE
/// The hit's base colour without the recipe: the card, the ground, the one colour texture; the mean where none can be read
vec3 gi_hit_albedo(uint instance, uint prim, vec2 bary, vec3 world, float width, float area, vec3 mean, out uint src) {
    src = RTH_NONE;
    if (instance >= uint(rth_recs.rec.length())) return mean;
    const uint kind = rth_recs.rec[instance].flags & 15u;
    vec3 colour;
    src = RTH_UNUSED;
    if (kind == 3u) return rth_card(instance, prim, bary, width, area, colour) ? (src = RTH_CARD, colour) : mean;
    if (kind == 4u) return rth_ground(instance, world, width, colour) ? (src = RTH_GROUND, colour) : mean;
    if (hx.hit.x < 1.5 && rth_texture(instance, prim, bary, width, area, colour) && !(any(isnan(colour)) || any(isinf(colour)))) return src = RTH_TEXTURE, colour;
    if (kind == 0u) src = RTH_NONE;
    return mean;
}
#else
vec3 gi_hit_albedo(uint instance, uint prim, vec2 bary, vec3 world, float width, float area, vec3 mean, out uint src) {
    return rt_refl_hit_albedo(instance, prim, bary, world, width, area, mean, src);
}
#endif

/// A hit's light, in place of the guess `blurred * tint(mean)`: the guess with the hit's own colour for the mean, and the grid's lights on it. blurred: the picture's blurred colour (before the tint); mean:
/// the instance's mean albedo; face: the way the hit looks; t: the ray's length to it. Returns the guess; `lit`: the lights' term, added after the sun's weight is put on the guess
vec3 gi_hit(vec3 blurred, uint instance, uint prim, vec2 bary, vec3 at, vec3 face, float t, float area, vec3 mean, out vec3 lit) {
    lit = vec3(0.0);
    const bool counting = hx.lights.w != 0.0;
    vec3 albedo = mean;
    uint src = RTH_OFF;
    if (hx.hit.x != 0.0) {
        // (a diffuse bounce: a wide cone, so the texture's coarse levels; a metre of a ray is half a metre of footprint)
        albedo = gi_hit_albedo(instance, prim, bary, at, max(t * 0.5, 0.05), area, mean, src);
        if (any(isnan(albedo)) || any(isinf(albedo))) albedo = mean, src = RTH_UNUSED;
    }
    if (counting) atomicAdd(gi_counts.c[0], 1u), atomicAdd(gi_counts.c[1u + min(src, 7u)], 1u);
    if (hx.lights.x != 0.0) {
        uint rays;
        bool found;
        const vec3 e = gi_hit_lights(at, face, rays, found);
        lit = albedo * e;
        if (counting) {
            atomicAdd(gi_counts.c[9], found ? 1u : 0u);
            atomicAdd(gi_counts.c[10], rays);
        }
    }
    return blurred * clamp(albedo * 2.0, vec3(0.0), vec3(2.0));
}
