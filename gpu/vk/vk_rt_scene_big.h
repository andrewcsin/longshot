// The scene's biggest instances (docs/ray-tracing.md, Big geometry): a diagnostic that names the geometry of the frame's top level with the largest extent, and the largest above the
// camera, with the passes that drew it; a test switch that leaves named geometries (or kinds of instance) out of the top level. Nothing here runs unless RX_VK_RT_SCENE_BIG,
// RX_VK_RT_SCENE_LEAVE, RX_VK_RT_SCENE_CTL or RX_VK_RT_SCENE_WHO is set: the hooks in vk_rt_scene.cpp cost one load (wanted()). It makes no Vulkan call.
#pragma once

#include <cstdint>
#include <string>

namespace mkwvk::rt::big {

/// Something here is asked for: the hooks do their work
bool wanted();
/// Something here needs the instances' numbers now: a list of the biggest (RX_VK_RT_SCENE_BIG), a leave rule or sun probes (the environment's, or the control file's words now). A control file that is set and holds
/// none of them (the usual idle one) needs none: the instance store may stay on and the instances are not listed
bool active();

/// A draw of the scene, of a sun cascade or of the static shadow map, as scene_note_draw sees it. `key` is the geometry's key (vk_rt_scene.cpp's GeoHash, the `geo` of the
/// logged frame's placed lines), for a mesh-shader draw its program's key. `pass` is rt_big::Pass
void drew(uint64_t key, uint64_t program, uint8_t pass, bool blend, bool depth_write, bool depth_test, uint32_t indices, bool mesh);

/// The geometry of an instance whose draw has indices (the position's stream and layout): what the box is read from
struct Geom {
    uint64_t vbuf = 0, vsize = 0, ibuf = 0;
    uint32_t stride = 0, pos = 0;
    int32_t count = 0, base_vertex = 0;
    uint8_t itype = 0, half = 0;
};

/// An instance about to go into the top level
struct Placed {
    uint64_t key = 0, program = 0;
    bool has_geom = false;   // (a static draw with indices: its box can be read; not terrain, skinned or mesh-shader draws)
    Geom g;
    float m[12]{};
    uint8_t mask = 0;
    uint32_t tris = 0;
    bool mesh = false, terrain = false, skinned = false, cascade = false, late = false, shown = false, kept = false;
    uint32_t cut_tex = 0;       // (a cut-out's alpha texture, its handle's id; 0: none known)
    float thr_raw = 0, thr_used = 0;   // (the draw's alpha reference c5[108] as read, and the one the bits are made with: rt_fade_policy.h)
    int64_t age = -1;           // (the frames since the camera drew a kept model; -1: drawn this frame, or not told)
    float fade_share = -1.0f, fade_near = -1.0f, fade_far = -1.0f;   // (the share the game's program discards beyond the texture's alpha, rt_fade_rule.h: all, -1: not read)
    const char* fade_words = nullptr;   // (what that program's discard reads, rt_fade_spirv.h's text; lives as long as the program's record)
    bool fade_hidden = false;   // (taken by no ray for it)
};

/// What the scene does with it: keep it, or leave it out of the top level (RX_VK_RT_SCENE_LEAVE, the control file)
enum class Verdict { kKeep, kLeft };
Verdict place(const Placed& p);

/// The box of a geometry's instance in the world (its own read once, as the placed instance's box is): false if the geometry does not read
bool world_box(uint64_t key, const Geom& g, const float m[12], float lo[3], float hi[3]);

/// A top level is being built: the camera's place, and the frame's list starts again
void frame(const float eye[3], bool eye_ok);

/// The sun probes (vk_rt_scene_who.h): the frame's list of instances is kept as it is now, the numbers of the top level this frame, for the answers that come some frames later
void hold();
/// What the kept list says of an instance: the line the report tells (geometry key, class, passes, programs, blend and depth state, box, mesh-shader or not)
std::string describe_held(uint32_t instance);
/// The probes' points (x, y of the picture, 0 to 1; RX_VK_RT_SCENE_WHO, the control file's `who=`): how many, up to eight
int who_points(float out[8][2]);

/// Once a present: the control file is read every 30, the report told every 600
void present(uint64_t presents);

}  // namespace mkwvk::rt::big
