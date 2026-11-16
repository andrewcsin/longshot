// Ray-traced lamp shadows (vk_rt_lamps.cpp, RX_VK_RT bit 16): the function that scales one lamp's light. It is not a program of its
// own: rt_lamp_spirv.h links everything here but main() into the fragment modules of the game's lit programs, and calls
// rt_lamp_main() at the end of the lamp path of their light loop, with the lamp's position (the record's words 8..10, read from the
// game's own list), the surface's and whether the record is a light at all (its type is not 5):
//     rt_lamp_in_pos = <lamp>;  rt_lamp_in_surface = <surface>;  rt_lamp_in_live = <record type != 5>;  rt_lamp_main();
// and what rt_lamp_out holds after multiplies the lamp's colour (its three phis' lamp operands), so the whole of that lamp's
// diffuse, specular and translucency is scaled, and the sun's path is not touched.
//
// One ray from the surface toward the lamp against the scene's top level, terminated on the first hit: 1 when nothing is between
// them, 0 when something is. No noise, no history, a sharp shadow edge: the lamp is a point (a lantern's glass is a sphere of radius
// 0.1, a spot a point too). Returns 1 without a ray when
//   - the record is not live (a skipped record: the game adds nothing for it and neither does this);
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
// The set's number below (7) is a placeholder: rt_lamp_spirv.h writes the program's free set over it.
#version 460
#extension GL_EXT_ray_query : require
#ifdef FULL   // (the build for a device with opacity micromaps: the scene's cut-out cards are cut by the game's alpha in the structure)
#extension GL_EXT_opacity_micromap : require
#define RAYS (gl_RayFlagsOpaqueEXT | gl_RayFlagsForceOpacityMicromap2StateEXT | gl_RayFlagsTerminateOnFirstHitEXT)
#else
#define RAYS (gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT)
#endif

layout(set = 7, binding = 0, std140) uniform LampFrame {
    vec4 eye;      // (xyz: the camera in the world; w: 1 for a draw into the scene's colour with the part on, 0 anything else: the answer is 1)
    vec4 bias;     // (x: metres, y: metres a metre of the surface's distance from the camera, z: metres a metre of the ray's length, w: the most)
    vec4 stop;     // (x: metres short of the lamp, y: share of the ray's length short of it, z: the longest ray, w: >= 0 forces the answer)
    ivec4 flags;   // (x: the rays' instance mask, y: 1 camera-relative positions, z: the frame's number, w unused)
} lf;
layout(set = 7, binding = 1) uniform accelerationStructureEXT rt_lamp_tlas;

vec3 rt_lamp_in_pos;
vec3 rt_lamp_in_surface;
bool rt_lamp_in_live;
float rt_lamp_out;

void rt_lamp_main() {
    rt_lamp_out = 1.0;
    if (!rt_lamp_in_live || lf.eye.w == 0.0) return;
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
    rayQueryInitializeEXT(q, rt_lamp_tlas, RAYS, uint(lf.flags.x), from, start, dir, end);
    while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) rt_lamp_out = 0.0;
}

void main() { rt_lamp_main(); }   // (called so that the function is kept: the linker leaves main out and finds it by its name)
