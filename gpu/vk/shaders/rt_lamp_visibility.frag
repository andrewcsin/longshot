// Ray-traced lamp shadows (vk_rt_lamps.cpp, RX_VK_RT bit 16): the function that scales one lamp's light. It is not a program of its
// own: rt_lamp_spirv.h links everything here but main() into the fragment modules of the game's lit programs, and calls
// rt_lamp_main() at the end of the lamp path of their light loop, with the lamp's position (the record's words 8..10, read from the
// game's own list), the surface's and the record's type (its word 0, a u32: 0 point, 1 spot, 2 sphere, 5 not a light, 100 the fairy
// that follows the player, 101..104 the volume-shaped lights):
//     rt_lamp_in_pos = <lamp>;  rt_lamp_in_surface = <surface>;  rt_lamp_in_type = <record word 0>;  rt_lamp_main();
// and what rt_lamp_out holds after multiplies the lamp's colour (its three phis' lamp operands), so the whole of that lamp's
// diffuse, specular and translucency is scaled, and the sun's path is not touched.
//
// One ray from the surface toward the lamp against the scene's top level, terminated on the first hit: 1 when nothing is between
// them, 0 when something is. No noise, no history, a sharp shadow edge: the lamp is a point (a lantern's glass is a sphere of radius
// 0.1, a spot a point too). Returns 1 without a ray when
//   - the record's type is 5 (a skipped record: the game adds nothing for it and neither does this);
//   - the type is 100, the fairy, and lf.flags.w is not 1 (her light stays the game's own, unshadowed: a light that follows
//     the player would otherwise put the shadows of everything around the player over the lanterns' own). lf.flags.w = 2, a test,
//     returns 0 for her instead: her light is off, so that the other lamps' shadows can be judged without it;
//   - the type is above 100: a volume-shaped light, not a point, so there is no one place to trace to;
//   - the frame says off (lf.eye.w == 0: a draw that is not into the scene's colour, the Ray tracing: show row set to the game's
//     own picture, a frame with no top level) or the position is not a number;
//   - the lamp is closer than the start offset, or the ray is shorter than what is kept off both ends.
// There is no geometric normal here (the lit programs' own normal is not found by the patch, and derivatives are not defined in
// the lamp loop's divergent control flow), so the ray's start is moved along the ray, not off the surface: by
//     start = min(lf.bias.x + lf.bias.y * (metres from the camera) + lf.bias.z * (the ray's length), lf.bias.w)
// (the offset grows with the distance from the camera because the structure's triangles are the game's own, and with the ray's
// length because a grazing ray of a long lamp leaves the surface later), and the ray stops short of the lamp:
//     end = min(length - lf.stop.x - lf.stop.y * length, lf.stop.z)
// (a lantern sits inside its own housing, and the game's records for lanterns are spheres of radius 0.1: stop.x defaults to 0.15 m
// so that the housing does not shadow its own light).
// The instance mask is lf.flags.x (vk_rt.h's classes; the cut-out classes only where the device has opacity micromaps, as for the
// sun's and the reflections' rays: the part takes them out otherwise). lf.stop.w >= 0 forces the answer (a test: 0 black, 1 as the
// game, in between): the patch's own proof in the game. lf.flags.y = 1: positions are camera-relative, the camera is added to both.
// The ALPHA build (a device with no opacity micromaps, RX_VK_RT_ALPHA=1, rt_alpha.glsl): the cut classes are in the mask, and the ray's
// loop confirms a candidate only where the instance's baked bits say solid (bindings 2 and 3: the instances' table and the bits), so
// that a leaf card or a character's discarding program casts what its alpha leaves. The first confirmed candidate still ends the ray.
// The set's number below (7) is a placeholder: rt_lamp_spirv.h writes the program's free set over it.
#version 460
#extension GL_EXT_ray_query : require
#ifdef FULL   // (the build for a device with opacity micromaps: the scene's cut-out cards are cut by the game's alpha in the structure)
#extension GL_EXT_opacity_micromap : require
#define RAYS (gl_RayFlagsOpaqueEXT | gl_RayFlagsForceOpacityMicromap2StateEXT | gl_RayFlagsTerminateOnFirstHitEXT)
#else
#ifdef ALPHA   // (the build for a device with no micromaps: the cut-outs' baked bits are tested in the ray's loop, rt_alpha.glsl)
#extension GL_GOOGLE_include_directive : require
#endif
#define RAYS (gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT)
#endif

layout(set = 7, binding = 0, std140) uniform LampFrame {
    vec4 eye;      // (xyz: the camera in the world; w: 1 for a draw into the scene's colour with the part on, 0 anything else: the answer is 1)
    vec4 bias;     // (x: metres, y: metres a metre of the surface's distance from the camera, z: metres a metre of the ray's length, w: the most)
    vec4 stop;     // (x: metres short of the lamp, y: share of the ray's length short of it, z: the longest ray, w: >= 0 forces the answer)
    ivec4 flags;   // (x: the rays' instance mask, y: 1 camera-relative positions, z: the frame's number, w: the fairy (type 100): 0 the game's own light, 1 shadowed too, 2 off)
} lf;
layout(set = 7, binding = 1) uniform accelerationStructureEXT rt_lamp_tlas;
#ifdef ALPHA
layout(set = 7, binding = 2, std430) readonly buffer AlphaTable { uvec4 rec[]; } rt_alpha_table;
layout(set = 7, binding = 3, std430) readonly buffer AlphaBits { uint w[]; } rt_alpha_bits;
#include "rt_alpha.glsl"
#else
#define RT_FLAGS(flags) (flags)   // (rt_alpha.glsl is for the ALPHA build: the other builds are what they were)
#define RT_PROCEED(q) while (rayQueryProceedEXT(q)) {}
#endif

vec3 rt_lamp_in_pos;
vec3 rt_lamp_in_surface;
uint rt_lamp_in_type;
float rt_lamp_out;

void rt_lamp_main() {
    rt_lamp_out = 1.0;
    if (rt_lamp_in_type == 5u || lf.eye.w == 0.0) return;
    if (rt_lamp_in_type == 100u && lf.flags.w != 1) {
        if (lf.flags.w == 2) rt_lamp_out = 0.0;   // (a test: her light off, to judge the other lamps' shadows without it)
        return;
    }
    if (rt_lamp_in_type > 100u) return;
    if (lf.stop.w >= 0.0) {
        rt_lamp_out = lf.stop.w;
        return;
    }
    vec3 from = rt_lamp_in_surface, to = rt_lamp_in_pos;
    if (lf.flags.y != 0) from += lf.eye.xyz, to += lf.eye.xyz;
    const vec3 d = to - from;
    const float len = length(d);
    if (!(len > 0.001) || !(len < 100000.0)) return;   // (not a number, or no distance)
    const vec3 dir = d / len;
    const float from_camera = distance(from, lf.eye.xyz);
    const float start = min(lf.bias.x + lf.bias.y * from_camera + lf.bias.z * len, lf.bias.w);
    const float end = min(len - lf.stop.x - lf.stop.y * len, lf.stop.z);
    if (!(end > start)) return;
    rayQueryEXT q;
    rayQueryInitializeEXT(q, rt_lamp_tlas, RT_FLAGS(RAYS), uint(lf.flags.x), from, start, dir, end);
    RT_PROCEED(q)
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) rt_lamp_out = 0.0;
}

void main() { rt_lamp_main(); }   // (called so that the function is kept: the linker leaves main out and finds it by its name)
