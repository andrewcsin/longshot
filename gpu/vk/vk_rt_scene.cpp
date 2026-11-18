// The scene's geometry as acceleration structures (vk_rt.h): what the other parts trace against.
//
// OoT's opaque world reaches the GPU as indexed triangle draws of the game's own vertex and index buffers, first into the
// scene's depth alone (the depth pre-pass), then again with the lighting. Each such draw is noted here before it is recorded
// (scene_note_draw), and the first scene_tlas of a frame turns the notes into a top level:
//  - a bottom level a geometry (Geo: the vertex stream, the index range, the base vertex), built once from the game's buffers
//    where they are (the imported pools and their VRAM mirrors are build inputs: vk_memory.cpp pool_usage) and kept; built
//    again only when the game wrote that memory since (the page write generations, vk_memory.cpp). At most
//    RX_VK_RT_BUILD_TRIS triangles (default 400000) and the scratch buffer's size are built a frame: an area's first frames
//    fill the structure over a few frames instead of stalling one. What no frame used for RX_VK_RT_KEEP frames (default 900)
//    goes, and the least recently used ones when they hold more than RX_VK_RT_BLAS_MB (default: an eighth of the video
//    memory, 768 to 4096: rt_budget.h).
//  - an instance a draw, its transform the draw's own: the vertex stage's uniform buffer 4 (NVN binding 1) starts with the
//    object-to-world matrix, 3 x 4 row major (what VkTransformMatrixKHR is), for every static model, and at 0x40 an origin
//    the vertex stages add after it (world = M * position + origin; 0 for most static models). One top level, built again
//    each frame from the frame's instances (a few hundred: under 0.1 ms).
//  - the skinned draws (Link, the other characters, the animals: vk_draw.cpp skin_check's layouts) have no fixed geometry:
//    each frame shaders/rt_scene_skin.comp skins their vertices into a buffer of ours (the arena), in world space, from the
//    game's vertex stream by device address and its bone palette as the draw reads it (copied: the stream's uniform
//    updates are over it), and a bottom level of their own is built again from it (prefer fast build), the draw's
//    indices read where the game has them. Its instance has no transform.
//  - the ground where it is a height field (triangle strips over a shared grid of RG32F vertices, the height from a texture
//    in the vertex stage, morphed between levels of detail by the camera's distance: Hyrule Field's ground, parts of
//    Kokiri Forest's) is evaluated the same way by shaders/rt_scene_terrain.comp, a bottom level a patch, built again only
//    when what places its vertices changed; its strip is turned into a triangle list once, in a buffer of ours.
// An instance's mask says what it is, so a ray can choose (the mask and gi parts asked for it): kOpaque 0x01 the solid world
// (static models, the terrain), kCascade 0x08 what only a sun cascade drew this frame (casters outside the camera's view, and
// the game's shadow-only blockers: a sheet over Hyrule Field's forest tunnel, invisible to the camera), kCutout 0x02 what the game draws with an alpha test (a fragment stage that discards, or alpha
// to coverage: leaves, grass cards, fences; in the structure as whole triangles), kSkinned 0x04 the skinned characters (those
// drawn with an alpha test are kCutout). Its front face is the game's, nothing is culled: a ray query's front face is the
// rasterizer's when TRIANGLE_FRONT_COUNTERCLOCKWISE is set for the draws whose NVN front face is clockwise (the game's clip
// space is OpenGL's, y up; seen with RX_VK_RT_DEBUG=tlasf: set the other way round, the whole world showed its back). Its custom index is its material's slot in a buffer of 16-byte records
// (rt::scene_materials: the mean albedo and alpha of its albedo texture, grey until known), found when the forward lighting
// draws the same geometry.
// The draws taken are those that write depth into the largest B10G11R11 + D32F target of the frame whose vertex stage's uniform
// buffer 3 is a camera of that size (vk_temporal.cpp's rule for the scene): the pre-pass, whatever its programs. And, once the
// frame has that scene, the draws into the sun's cascades (depth alone, D16): the game culls each pass to its own view, and
// what casts into the picture from outside the camera's is only drawn there (RX_VK_RT_CASCADES=0: the pre-pass alone).
// The same geometry at the same place is in the top level once, whichever pass drew it.
// The task/mesh draws (grass, flowers, ferns, the trees' foliage) have no vertex buffer. With the renderer's compute fallback
// for mesh shaders (RX_VK_MESH_SHADERS=compute) each one's mesh stage writes its primitives' corners into the fallback's
// records buffer; right after such a draw of the pre-pass shaders/rt_scene_mesh.comp turns them into world-space
// triangles in a buffer of ours (the next mesh draw takes the records again), and a bottom level of its own is built from
// them each frame, its instances kFoliage. Its size follows the draw's count, read back a few frames late. Natively
// (the default mode) they stay out: nothing can be read of a mesh stage's output.
// Their cards are cut as the game cuts them, in the structure itself: an opacity micromap (VK_EXT_opacity_micromap, two
// states, 64 micro-triangles a triangle) over each such bottom level, made each frame by shaders/rt_scene_omm.comp from the
// card's texture coordinates in its records and the alpha of the program's array texture. A ray passes where the game
// discards (RX_VK_RT_OMM=0: whole triangles). A ray's shader must declare the capability for it (GL_EXT_opacity_micromap
// and gl_RayFlagsForceOpacityMicromap2StateEXT among its flags): measured, without it this driver takes the cards whole,
// and with it Kokiri's agreement with the raster depth goes from 80.8 % to 89.4 %. No pipeline flag is needed.
// What writes the scene's depth after the frame's top level was built (the mask part asks for it at the light mask's
// combine, before the forward lighting) and was not in the pre-pass is carried into the next frame's (a skinned draw with
// its palette as it was, copied on the CPU: a frame late, but there).
// What is NOT in the structure is listed in docs/ray-tracing.md, and counted by reason in the status line.
//
// RX_VK_RT_DEBUG=tlas | tlasn | tlasd | tlasi | tlasf: shaders/rt_scene_debug.comp over the scene's colour (after the world's
// fog composite, 1a7482c0ec9991ea), primary rays against the top level compared with the scene's depth; the shares of pixels
// that agree are logged every 120 presents. RX_VK_RT_DEBUG_GAIN=<x>: its brightness (the game's exposure follows it);
// RX_VK_RT_DEBUG_MASK=<mask>: the instances its rays take (0xff: all; 5: the solid world and the characters).
// RX_VK_RT_DEBUG_FILE=<file>: the view's name and mask read from that file every 30 presents ("tlasn 5"; "build": the top
// level built with no picture; "off"; "log": the next frame's candidates logged as RX_VK_RT_SCENE_LOG does), to look at
// several in one run.
// RX_VK_RT_SCENE_LOG=<n>: the n-th frame with a scene, every candidate draw logged with its vertex layout and object block.
// RX_VK_RT_SCENE_SPV=<folder>: and the SPIR-V of those draws' programs written there (from the program cache), to read
// what their vertex stages do.
// Nothing here runs unless ray tracing is on (RX_VK_RT, or the Graphics tab's Ray tracing rows): the extensions are not even asked for.
#include "vk_rt.h"
#include "vk_menu.h"   // (opts.rt_*: the Graphics tab's Ray tracing rows, rt::mode)

#include <algorithm>
#include <atomic>
#include <deque>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dlss_actor.h"   // (the skinned draws' vertex layouts, as the upscalers' actor motion names them)
#include "vk_rt_casters.h"   // (ours, not #727's)
#include "rt_kept_swap.h"     // (ours, not #727's: a remembered copy a level of detail has replaced)
#include "rt_kept_gone.h"     // (ours, not #727's: a remembered copy the game has replaced)
#include "rt_cloth_keep.h"    // (ours, not #727's: the swaying cloth's entries, their keys, their mesh slots)
#include "rt_cut_rules.h"     // (ours, not #727's: hulls and the cascades' cards)
#include "rt_blas_compact.h"  // (ours, not #727's: bottom-level compaction's bookkeeping, blascompact=1)
#include "vk_rt_cloth.h"     // (ours, not #727's: RX_VK_RT_CLOTH_PROBE, and the swaying cloth's capture)
#include "vk_rt_glass.h"   // (ours, not #727's: window glass that lets rays through)
#include "vk_gprof.h"
#include "rt_budget.h"
#include "rt_di_policy.h"   // (ours, not #727's: bit 32's gate)
#include "vk_rt_emit.h"
#include "vk_rt_emitters.h"   // (the emitter lights: the hooks of scene_note_draw and scene_tlas)
#include "vk_rt_alphax.h"   // (ours, not #727's: the blockers only the static shadow map draws)
#include "vk_rt_fade.h"   // (ours, not #727's: the cut-outs' alpha reference, rt_fade_policy.h)
#include "vk_rt_fadeout.h"   // (ours, not #727's: what the game's program discards beyond the alpha, rt_fade_rule.h)
#include "vk_rt_temple.h"   // (ours, not #727's: inside a building, rt_temple_policy.h)
#include "vk_rt_hit.h"
#include "vk_rt_census.h"
#include "vk_rt_hitrec.h"
#include "rt_scene_big_policy.h"   // (ours, not #727's: the biggest instances, the leave list, the sun probes: vk_rt_scene_big.h)
#include "vk_rt_scene_big.h"
#include "vk_rt_scene_who.h"
#include "vk_rt_holes.h"   // (ours, not #727's: a terrain patch open at the game's holes, without micromaps)
#include "rt_sunpass.h"   // (ours, not #727's: the sun through a confirmed opening)
#include "vk_rt_cost.h"   // (ours, not #727's: RX_VK_RT_COST, where the top level's CPU time goes)
#include "vk_rt_inst.h"   // (ours, not #727's: RX_VK_RT_PERSIST, the instances that keep their slot in the top level)
#include "vk_rt_bindless.h"   // (ours, not #727's: the store's bound looks at the bindless table the records keep in use)
#include "vk_rt_omm.h"
#include "vk_shader.h"
#include "vk_texture.h"

#include "shaders/rt_scene_debug_comp_spv.h"
#include "shaders/rt_scene_debug_full_comp_spv.h"
#include "shaders/rt_scene_mean_array_comp_spv.h"
#include "shaders/rt_scene_mean_ground_comp_spv.h"
#include "shaders/rt_scene_mean_comp_spv.h"
#include "shaders/rt_scene_emission_comp_spv.h"
#include "shaders/rt_flame_emit_comp_spv.h"   // (ours, not #727's: the flip-book flame sprites' emission job)
#include "rt_flame_sprite.h"
#include "shaders/rt_scene_mesh_comp_spv.h"
#include "shaders/rt_scene_cut_comp_spv.h"
#include "shaders/rt_scene_cut_holes_comp_spv.h"
#include "shaders/rt_scene_omm_comp_spv.h"
#include "shaders/rt_scene_omm_shape_comp_spv.h"
#include "shaders/rt_scene_skin_comp_spv.h"
#include "shaders/rt_scene_terrain_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk {
uint64_t fallback_records_now();   // (vk_draw.cpp: the mesh fallback's records buffer, the last fallback draw's on this thread)
uint32_t stage_cbuf_word(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset);   // (vk_shader.cpp)
}

namespace mkwvk::rt {

int mode() {
    // (RX_VK_RT over the Graphics tab's Ray tracing rows, vk_menu.h opts.rt_*: those are loaded by menu_init, before the
    // device is made and its extensions chosen, the first call. Read once: every part decides at the start)
    static const int m = [] {
        const char* e = getenv("RX_VK_RT");
        const int asked_rows = e ? atoi(e) : (opts.rt_ao ? kAO : 0) | (opts.rt_shadows ? kShadow : 0) | (opts.rt_gi ? kGI : 0) | (opts.rt_refl ? kRefl : 0) | (opts.rt_lamps ? kLamp : 0) |
                                  (opts.rt_di ? kDI : 0) | (opts.rt_pt ? kPath : 0);   // (ours, not #727's: the lantern lights' bit, the path-traced mode's)
        const int asked = (rt_di::path_asked_bits() = asked_rows, rt_di::path_run_bits(asked_rows, getenv("RX_VK_RT_PT_ALSO")));   // (ours, not #727's: with the path-traced mode on the other parts do not run, rt_di_policy.h path_run_bits)
        if (rt_di::refused(asked)) logf("vk: rt di: RX_VK_RT bit 32 (the lantern lights in the picture) is only possible injected (RX_VK_RT_DI_WAY=inject, or RX_VK_RT_GUIDES=0), and the injected way needs bit 4 (global illumination), which is not on: they are off; the deferred way, the default, needs no other bit");   // (ours, not #727's)
        return rt_di::gate(asked);   // (ours, not #727's: bit 32 only with bit 4)
    }();
    return m;
}

const char* debug_view() {
    static const char* v = getenv("RX_VK_RT_DEBUG") ? getenv("RX_VK_RT_DEBUG") : "";
    return v;
}

namespace {
// (VK_EXT_transform_feedback: a draw whose vertex rule is not known here (particles, instanced models) is run once more with
// its own vertex stage, its clip positions captured: xfb_capture)
bool xfb_asked = false, xfb_ok = false;
/// The falling leaves (Kokiri's): the game draws them over the lit scene, depth tested and not written, and in none of its
/// sun cascades, so its own light gives them no shadow. RX_VK_RT_LEAF_PROGS=<key>,...: the programs whose scene draws are
/// captured by transform feedback for the sun's rays alone (kBlocker: no reflection, GI bounce or AO ray meets them), each
/// frame, placed in the next frame's top level (they are drawn after this frame's), and cut by their quad's texture alpha
/// (leaf_note). 5bea5f63bbd3d665 by default: an instanced quad its vertex stage places from the game's particle buffers
/// (found by per-draw readback at the Kokiri spawn; 4a91d92f1b5a8d3e is the leaves lying on the path). =none: none, and
/// transform feedback is then asked for only with RX_VK_RT_XFB
constexpr const char* LEAF_DEFAULT = "5bea5f63bbd3d665";
const std::unordered_set<uint64_t>& leaf_programs() {
    static const std::unordered_set<uint64_t> keys = [] {
        std::unordered_set<uint64_t> k;
        const char* e = getenv("RX_VK_RT_LEAF_PROGS");
        if (!e) e = LEAF_DEFAULT;
        for (const char* q = e; *q;) {
            char* end;
            const uint64_t v = strtoull(q, &end, 16);
            if (end == q) break;
            k.insert(v), q = *end ? end + 1 : end;
        }
        return k;
    }();
    return keys;
}
bool leaf_program(uint64_t key) { return leaf_programs().count(key) != 0; }
bool leaves_wanted() { return !leaf_programs().empty(); }
VkPhysicalDeviceTransformFeedbackFeaturesEXT f_xfb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
PFN_vkCmdBindTransformFeedbackBuffersEXT xfb_bind = nullptr;
PFN_vkCmdBeginTransformFeedbackEXT xfb_begin = nullptr;
PFN_vkCmdEndTransformFeedbackEXT xfb_end = nullptr;
thread_local bool xfb_wanted = false;   // (this thread's last draw: its capture asked for, scene_xfb_wanted)
thread_local bool native_wanted = false;   // (this thread's last native mesh draw: its capture asked for, scene_mesh_capture_wanted)

// ---- the device ---------------------------------------------------------------------------------------------------------
bool asked = false;                 // (the extensions are in the device's list)
std::atomic<bool> traces{false};    // (and their features and functions are there: scene_supported)
VkPhysicalDeviceAccelerationStructureFeaturesKHR f_as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR};
VkPhysicalDeviceRayQueryFeaturesKHR f_rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
// (the extension's functions, loaded here and not in vk_loader.h: nothing else calls them)
PFN_vkCreateAccelerationStructureKHR as_create = nullptr;
PFN_vkDestroyAccelerationStructureKHR as_destroy = nullptr;
PFN_vkGetAccelerationStructureBuildSizesKHR as_sizes = nullptr;
PFN_vkCmdBuildAccelerationStructuresKHR as_build = nullptr;
PFN_vkGetAccelerationStructureDeviceAddressKHR as_address = nullptr;
PFN_vkCmdWriteAccelerationStructuresPropertiesKHR as_props = nullptr;   // (ours, not #727's: bottom-level compaction, blascompact=1)
PFN_vkCmdCopyAccelerationStructureKHR as_copy = nullptr;
bool omm_asked = false, omm_ok = false;   // (VK_EXT_opacity_micromap: listed and asked for; its feature and functions there)
VkPhysicalDeviceOpacityMicromapFeaturesEXT f_omm{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT};
PFN_vkCreateMicromapEXT mm_create = nullptr;
PFN_vkDestroyMicromapEXT mm_destroy = nullptr;
PFN_vkCmdBuildMicromapsEXT mm_build = nullptr;
PFN_vkGetMicromapBuildSizesEXT mm_sizes = nullptr;
// (VK_KHR_ray_tracing_position_fetch: a hit's triangle read from its bottom level, for a normal a hit. The bottom levels are
// then built with ALLOW_DATA_ACCESS)
bool fetch_asked = false, fetch_ok = false;
VkPhysicalDeviceRayTracingPositionFetchFeaturesKHR f_fetch{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_POSITION_FETCH_FEATURES_KHR};
VkBuildAccelerationStructureFlagsKHR data_access() { return fetch_ok ? (VkBuildAccelerationStructureFlagsKHR)VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DATA_ACCESS_KHR : 0; }
uint32_t scratch_align = 256;       // (minAccelerationStructureScratchOffsetAlignment)

int env_int(const char* name, int unset) {
    const char* e = getenv(name);
    return e && *e ? atoi(e) : unset;
}

// ---- what is kept -------------------------------------------------------------------------------------------------------
/// A bottom level's identity: the triangles a draw takes from the game's buffers (GPU addresses)
struct Geo {
    uint64_t vbuf = 0, vsize = 0;   // (the position's vertex stream)
    uint64_t ibuf = 0;              // (the draw's first index)
    uint32_t stride = 0, pos = 0;   // (bytes: a vertex, the position in it)
    int32_t count = 0, base_vertex = 0;
    uint8_t itype = 0;              // (1: 16-bit indices, 2: 32-bit)
    uint8_t half = 0;               // (the position is RGBA16F, else RGB32F)
    bool operator==(const Geo& o) const {
        return vbuf == o.vbuf && vsize == o.vsize && ibuf == o.ibuf && stride == o.stride && pos == o.pos && count == o.count &&
               base_vertex == o.base_vertex && itype == o.itype && half == o.half;
    }
};
uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    return h * 0xff51afd7ed558ccdull;
}
struct GeoHash {
    size_t operator()(const Geo& g) const {
        uint64_t h = 0x5bd1e995;
        for (uint64_t v : {g.vbuf, g.vsize, g.ibuf, (uint64_t)g.stride << 32 | g.pos, (uint64_t)(uint32_t)g.count << 32 | (uint32_t)g.base_vertex,
                           (uint64_t)g.itype << 8 | g.half})
            h = mix(h, v);
        return (size_t)h;
    }
};

struct Blas {
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    uint64_t address = 0, bytes = 0, scratch = 0;
    uint32_t vertices = 0;   // (a skinned draw's: the vertices it reaches from its base vertex, its largest index + 1)
    uint32_t gen = 0;        // (memory_generation when it was built: its buffers written since are built again)
    uint64_t params = 0;     // (a terrain patch's: what it was last built from, hashed)
    uint64_t cid = 0;        // (ours, not #727's: its id in the compaction's table while it has one)
    bool compact_flag = false, compacted = false;   // (ours, not #727's: its structure was made for builds with ALLOW_COMPACTION; the structure in place is the compacted one)
    uint64_t used = 0;       // (the frame a draw last asked for it)
    uint64_t built = 0;      // (the frame it was last built; 0: never, it is in no top level)
    uint64_t queued = 0;     // (the frame its build was last recorded)
    uint64_t retry = 0;      // (not made: tried again from this frame)
    uint32_t rebuilds = 0;
    VkMicromapEXT mm = VK_NULL_HANDLE;   // (an alpha-tested model's: its triangles' opacity, built with it)
    VkBuffer mm_buffer = VK_NULL_HANDLE;
    VmaAllocation mm_memory = nullptr;
    uint64_t mm_scratch = 0;
    bool cut = false;        // (made for a build with a micromap)
    bool shown = false;      // (the scene's pre-pass has drawn this geometry)
    // (a skinned object's: the mean of its bones' positions in the world when last drawn, the frame it was, the frames it was
    // drawn on. Its draws are matched to it by that place, so the same object keeps its own bottom level whatever the game
    // draws or leaves out before it)
    float anchor[3]{};
    uint64_t drawn = 0;
    uint32_t seen = 0;
};

/// A skinned draw's vertex layout and palette (dlss_actor.h's names; vk_draw.cpp skin_check's rules)
struct Skin {
    uint64_t bones = 0;      // (the palette: 3 x 4 row-major matrices)
    uint32_t nbones = 0, formats = 0, sets = 0;
    uint32_t joints[2]{}, weights[2]{};
};

/// shaders/rt_scene_terrain.comp's push constants
struct TerrainPush {
    uint64_t vertices, result;
    float place[4], corners[4], uv[4], eye[4], morph[4], height[2];
    uint32_t stride, count;
};
static_assert(sizeof(TerrainPush) == 112, "rt_scene_terrain.comp's push constants");

/// An alpha-tested draw's cut (shaders/rt_scene_cut.comp): where its texture coordinates are, how the vertex stage passes
/// them, the texture whose alpha the fragment stage tests and against what
struct Cut {
    uint64_t buf = 0, size = 0;       // (the coordinates' vertex stream)
    uint32_t stride = 0, offset = 0;
    uint32_t format = 0;              // (NVN's; 0: no cut known, whole triangles)
    uint32_t tex = 0;                 // (the texture's handle)
    float m[6]{1, 0, 0, 1, 0, 0};
    float threshold = 0.5f;
    float thr_raw = std::numeric_limits<float>::quiet_NaN();   // (ours, not #727's: the draw's c5[108] as read, for the fade rule and the probes' line: rt_fade_policy.h)
};
/// shaders/rt_scene_cut.comp's push constants
struct CutPush {
    uint64_t vertices, indices, data, triangles;
    float m[6], threshold;
    uint32_t vskew, iskew, stride, vbytes, base_vertex, count, format, level, wide;
};
static_assert(sizeof(CutPush) == 96, "rt_scene_cut.comp's push constants");
struct CutJob {
    CutPush push;
    VkImageView view;
    bool holes = false;   // (a terrain patch's: its positions and the patch's map of holes, shaders/rt_scene_cut.comp's HOLES)
};
constexpr uint32_t kHoles = 0x100;   // (Cut::format of a terrain patch: no NVN format)

/// A draw of the frame's scene: its geometry and where it is
struct Note {
    uint32_t ground = 0;   // (a terrain patch's: its map's texture id, the key of its material, ground_map)
    Geo g;
    Cut c;
    float m[12];             // (object to world, 3 x 4 row major, its origin added; a skinned draw's: the origin alone)
    uint64_t program = 0;
    bool skinned = false, terrain = false;
    uint8_t mask = 0x01;     // (vk_rt.h's kOpaque, kCutout, kSkinned)
    bool ccw = false;        // (the draw's front face is counter-clockwise)
    bool cascade = false;    // (drawn into one of the sun's cascades, not the scene)
    bool late = false;       // (drawn after its frame's top level was built: carried)
    uint8_t cmask = 0;       // (ours, not #727's: the draw's colour write mask of its first target: 0 is a depth-only draw)
    bool plain = false;      // (ours, not #727's: the draw's fragment stage writes a constant: no texture, no discard; a pre-pass draw of an opaque model or a hull, hulls=0|1)
    bool pane = false;       // (ours, not #727's: a window program's lit draw taken as an ordinary camera instance, glassintake: carried or not, it keeps the camera's class)
    hrec::Uv tex_uv;         // (its texture coordinate stream, RX_VK_RT_HIT: vk_rt_hitrec.h)
    std::vector<uint8_t> palette;   // (a skinned draw carried from the frame before: its bones as they were then)
    Skin k;
    TerrainPush t;           // (a terrain patch's: all but the addresses)
    uint32_t tex = 0;        // (and its height texture's handle, its strip's restart index)
    uint32_t restart = 0;
    // (a note kept past its draw (the static shadow map's, carried): memory_generation and the frame when noted. Its streams
    // written since may hold other geometry (another area's, after a teleport): scene_tlas checks before it builds from them)
    bool checked = false;
    uint32_t noted = 0;
    uint64_t noted_frame = 0;
    uint32_t inst = 0;       // (ours, not #727's: the instance store's slot + 1 while a static shadow map caster is kept there, vk_rt_inst.h)
    uint64_t object = 0;     // (its object block's address: a tinted record's key with the geometry, material_note)
    fadeout::Facts fade;     // (ours, not #727's: what the game's program discards of it beyond the texture's alpha, vk_rt_fadeout.h; share -1: not read)
};

/// A static model the camera's pass drew, kept for the frames it does not: a caster out of view (scene_tlas)
struct Remembered {
    // (the three the loop over the map reads of each entry first, in the line its node's link is in: ours, not #727's, the order only)
    uint64_t seen = 0;     // (the frame the camera's pass last drew it at this place)
    uint32_t frames = 0;   // (how many it has: what moves is at a place for one)
    uint32_t inst = 0;     // (ours, not #727's: the instance store's slot + 1 while it is kept there; kDormant: let go for the kept set's bound)
    bool preload = false;  // (ours, not #727's: of the preload set: keepall=1; not aged, not let go for the distance, its own cap, the first let go for the memory)
    // (ours, not #727's: what tells a copy the game has replaced from one that is out of sight, rt_kept_gone.h: the frame a sun cascade last drew its key, the distance the camera's pass last drew it at, its sphere)
    uint64_t cseen = 0;
    float seen_d = 0.0f, sc[3] = {}, sr = 0.0f;
    uint64_t streak = 0;   // (the frame its current run of the camera's draws began, rt_kept_swap.h)
    bool sphere = false, cascade_known = false;   // (cascade_known: a sun cascade has drawn this geometry's key)
    Note n;
};

/// A strip's triangles as a list, in a buffer of ours
struct Strip {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    uint64_t address = 0, retry = 0;
    uint32_t count = 0, vertices = 0;
};
struct TerrainJob {
    TerrainPush push;
    VkImageView view;
};

/// shaders/rt_scene_mesh.comp's push constants
struct MeshPush {
    float inv_vp[16];
    uint64_t records, result, count;
    uint32_t words, cap, pos, header;
    uint64_t pool;                   // (a static shadow map's draw: the area's pool, header bit 30)
    uint32_t pool_bytes, pad;
};
static_assert(sizeof(MeshPush) == 120, "rt_scene_mesh.comp's push constants");
/// A mesh draw across frames (its program and which draw of it in the frame): its bottom level, the corners it is sized for
struct MeshEntry {
    Blas b;
    uint32_t slot = 0, cap = 0;
    uint32_t material = 0;           // (a card's: its array texture's record in the materials)
    bool ccw = false;                // (the draw's front face is counter-clockwise)
    uint64_t program = 0;
    bool cascade = false;            // (a draw of one of the sun's cascades: a caster as the sun sees it)
    bool xfb = false;                // (captured by transform feedback: scene_xfb_end)
    bool pooled = false;             // (a mesh draw of the static shadow map: its triangles in the area's pool, capture_static_mesh)
    uint64_t cloth_used = 0, cloth_shape = 0;   // (ours, not #727's: the frame a swaying draw was last captured, and the shape of the index stream that wrote it)
    bool cut_failed = false;   // (ours, not #727's: a cascade's mesh draw whose program cuts out and whose cut was not baked: a blocker, cascut=0|1)
    bool has_note = false, cloth_cascade = false;   // (ours, not #727's: a swaying cloth draw taken by transform feedback: the note its rest shape would have had, kept to place the captured bottom level by the same place())
    Note note;
    bool leaf = false;               // (a falling leaf's draw, leaf_note: kBlocker, cut by its quad's micromap)
    uint64_t leaf_cut = 0;           // (that micromap's key in State::leaf_cuts; 0: whole triangles)
    bool leaf_omm = false;           // (its bottom level was made with that micromap)
    uint64_t captured = 0;           // (the frame it was: its count is read back a few frames on)
    bool cards = false;              // (its bottom level has an opacity micromap)
    hit::Region alpha;               // (or its cards' bits, rt::hit, where the device has none: made with the capture, kept as long as the bottom level)
    hit::Why alpha_why = hit::Why::kSolidMesh;   // (and why it has none: the census, RX_VK_RT_ALPHA_CENSUS)
    VkMicromapEXT mm = VK_NULL_HANDLE;
    VkBuffer mm_buffer = VK_NULL_HANDLE;
    VmaAllocation mm_memory = nullptr;
    uint64_t mm_scratch = 0;
};
struct MeshDraw {
    uint64_t key, offset;
    uint32_t cap;
    bool cards;
    uint64_t omm;                    // (in the micromaps' arena: its triangles' states, then their VkMicromapTriangleEXT)
    bool kept = false;               // (not captured this frame: its bottom level of a frame before stands)
    uint64_t vertices = 0, states = 0;   // (a pooled draw's: where its triangles and their opacity are; 0: in the frame's arenas)
};
/// shaders/rt_scene_omm.comp's push constants
struct OmmPush {
    uint64_t records, data, triangles;
    uint32_t words, count, uv, header;
    float threshold, lod;
};
static_assert(sizeof(OmmPush) == 48, "rt_scene_omm.comp's push constants");

constexpr uint32_t kMaterials = 4096;   // (records in the materials' buffer: 64 KB, one vkCmdUpdateBuffer)
struct Material {
    uint32_t slot = 0;       // (0: not known, grey)
    // (the programs whose draw of it had no albedo, and the frame each is asked again: the pre-pass's program samples a
    // pattern to fade by and found nothing; held off as one, it kept the lighting's draw of the same frame from being asked)
    uint64_t prog[2]{}, retry[2]{};
};
struct MeanJob {
    uint32_t slot;
    nvn_tex tex;             // (the texture as the game registered it: its view is asked again when the mean is taken, a
    nvn_view view;           // frame on, since the cache's textures come and go between)
    bool has_view;
    bool array = false;      // (an array texture, every layer of it: the mesh draws' cards)
    float tint[3] = {1, 1, 1};   // (the draw's colour times the albedo: material_tint)
};
/// A glowing material's emission (shaders/rt_scene_emission.comp): its mask texture's mean times the colour the CPU found
struct EmissionJob {
    uint32_t slot;
    nvn_tex tex;
    nvn_view view;
    bool has_view;
    float scale[4];
};
/// A terrain patch's material: its map's ids through its layers' table to the means of the ground's albedo array
/// (shaders/rt_scene_mean_ground.comp)
struct GroundJob {
    uint32_t slot;
    nvn_tex albedo, map;
    nvn_view albedo_view, map_view;
    bool albedo_has_view, map_has_view;
    uint32_t table[31];
};

/// shaders/rt_scene_skin.comp's push constants
struct SkinPush {
    float origin[4];
    uint64_t vertices, bones, result;
    uint32_t nbones, stride, count, pos, sets, joints[2], weights[2], formats;
};
static_assert(sizeof(SkinPush) == 80, "rt_scene_skin.comp's push constants");

struct Camera {
    bool valid = false;
    float vp[16]{};          // (world to clip, row major: clip = M * position)
    float eye[3]{};
    uint32_t width = 0, height = 0;
};

enum Reason { R_TAKEN, R_MESH, R_INDIRECT, R_ARRAYS, R_PRIM, R_INSTANCED, R_INDEX8, R_FORMAT, R_LAYOUT, R_SKINNED, R_BLOCK, R_CAPTURE, R_COUNT };
const char* const reason_names[R_COUNT] = {"taken", "mesh shader", "indirect", "not indexed", "not triangles", "instanced",
                                           "8-bit indices", "position format", "vertex layout", "skinned", "no object block",
                                           "not captured"};

struct Dead {
    uint64_t frame;
    std::function<void()> free;
};

struct State {
    std::recursive_mutex mu;
    // this frame's scene
    uint64_t frame = ~0ull;          // (texture_frame_no the notes are of)
    std::vector<Note> notes;
    std::vector<Note> late, carried;   // (drawn after this frame's top level was built; and those of the frame before, for this one's)
    std::unordered_set<uint64_t> geos; // (the geometries noted this frame, outside the cascades)
    std::unordered_set<uint64_t> late_geos;   // (ours, not #727's: the geometries of this frame's late instances: asked by scene_instance_class)
    uint64_t cam_block = 0;            // (the scene's camera block: a layer of the scene is drawn with the same)
    VkBuffer palettes = VK_NULL_HANDLE;   // (the carried skinned draws' palettes, written each frame they are used)
    VmaAllocation palettes_memory = nullptr;
    uint64_t palettes_address = 0;
    Texture* depth = nullptr;        // (the scene's depth target: the notes' draws wrote it)
    uint32_t depth_level = 0, depth_layer = 0;
    uint64_t area = 0;
    Camera cam;
    uint64_t cam_addr = 0, cam_gen = ~0ull;   // (the last camera block read, and ub_generation then: read once a change)
    uint32_t cam_w = 0, cam_h = 0;
    bool cam_ok = false;
    Camera cam_read;
    uint32_t reasons[R_COUNT]{};
    // the structures
    std::unordered_map<Geo, Blas, GeoHash> blas;
    std::unordered_map<uint64_t, Remembered> remembered;   // (by geometry and place, as `placed`)
    // (the casters of the game's static sun shadow map: what it draws into its 12288 x 12288 depth target when an area loads,
    // kept for the area: scene_note_draw)
    std::vector<Note> statics;
    std::vector<size_t> statics_gone;   // (statics whose memory was written since noted: erased before the next frame's pass)
    std::unordered_set<uint64_t> static_keys;
    uint64_t static_frame = 0;   // (the frame of the last such draw: a new batch after a pause and a loading screen is another area's)
    bool static_merge = false;   // (the batch now is the same area's map drawn again in part: joins the set, no mesh captures)
    uint64_t static_added = 0;   // (casters the batch now added to the set: its log line)
    uint64_t static_left[R_COUNT]{}, static_draws = 0, static_mesh = 0;   // (the batch's draws: all, mesh draws, left out by reason)
    // (the static shadow map's mesh draws: captured once when the area loads into a pool that lasts the area)
    VkBuffer pool = VK_NULL_HANDLE;
    VmaAllocation pool_memory = nullptr;
    uint64_t pool_address = 0, pool_bytes = 0;
    bool pool_tried = false, pool_reset = true;
    std::vector<uint64_t> static_mesh_keys;
    std::unordered_map<uint64_t, uint32_t> static_mesh_nth;
    bool mesh_static = false;   // (the mesh draw noted is one of the static shadow map's)
    uint64_t static_mesh_asked = 0, static_mesh_done = 0;
    float remembered_eye[3]{};                             // (the camera's place the frame before: a jump is another place)
    uint64_t st_remembered = 0;
    uint32_t preloaded = 0;   // (ours, not #727's: remembered models marked as the preload set)
    bool vram_hot = false;    // (ours, not #727's: the video memory is over the bound: idle bottom levels are freed and no kept caster builds a new one, vram_idle_pass)
    uint64_t st_idle_freed = 0, st_idle_bytes = 0, st_idle_freed_seen = 0, st_idle_bytes_seen = 0, st_idle_spared = 0, st_idle_spared_bytes = 0;
    kept_swap::CoDrawn codrawn;   // (ours, not #727's: the pairs of geometries the camera drew in one frame where their spheres overlap: parts of one thing, never levels of detail of it)
    uint64_t st_swap = 0, st_swap_pairs = 0, st_swap_coarser = 0;
    uint64_t tot_swap = 0, tot_gone = 0, tot_cloth_copies = 0, tot_bound[inst::bound::kReasons]{};   // (ours, not #727's: remembered copies let go since the start, by rule: the line casters_taken_report prints)
    uint64_t st_cloth_rest_kept = 0, tot_cloth_rest_kept = 0;   // (ours, not #727's: the copies of swaying draws with no capture of their own, kept as their rest shape)
    std::unordered_map<uint64_t, uint32_t> note_head;   // (ours, not #727's: the frame's notes by geometry, the last note of each: the cut-out a lit draw gives them, preupgrade) ...
    std::vector<uint32_t> note_next;                    // (... and the note before it of the same geometry, by note index: ~0 none)
    std::unordered_set<uint64_t> cloth_mesh_keys;       // (the keys of the swaying draws' entries in S.meshes: the lists above look at these alone)
    uint64_t st_upgrade_already = 0;   // (ours, not #727's: lit cut-out draws whose geometry's notes were cut-outs already)
    uint64_t st_pane = 0, st_pane_had = 0, st_pane_late = 0, st_upgraded = 0, st_upgrade_misses = 0, tot_pane = 0, tot_pane_had = 0, tot_pane_late = 0, tot_upgraded = 0;
    std::unordered_set<uint64_t> cut_objects;           // (ours, not #727's: the object blocks of lit cut-out draws, kept across frames: a hull of a cut-out object shares one)
    std::unordered_set<uint64_t> hull_told, cascade_told, lit_geos, hull_geos;   // (ours, not #727's: lit_geos: the geometries any lit draw drew; hull_geos: those left out, counted apart)
    std::unordered_map<uint64_t, uint64_t> plain_first;   // (the frame the pre-pass first drew a geometry with a constant program)
    uint64_t st_hull = 0, tot_hull = 0, st_cas_cut = 0, tot_cas_cut = 0;   // (ours, not #727's: hulls left out; cascade mesh draws made blockers)
    uint64_t st_near_spared = 0, tot_near_spared = 0;   // (ours, not #727's: remembered casters within RX_VK_RT_KEEP_NEAR a memory rule would have taken, kept)
    uint64_t st_budget_orphans = 0, st_budget_referred = 0, tot_budget_referred = 0;   // (ours, not #727's: bottom levels freed for the budget: nothing refers to them / a kept copy or a draw does)
    uint64_t warp_frame = 0, st_warp_freed = 0, st_warp_bytes = 0;   // (ours, not #727's: the frame the camera last jumped, and what warp_free_pass freed)
    bool warp_pending = false;
    uint64_t st_jump_kept = 0, st_jump_cleared = 0, tot_jump_kept = 0, st_cloth_kept = 0, tot_cloth_kept = 0, st_thrash = 0, st_thrash_quick = 0, tot_thrash = 0, tot_thrash_quick = 0, tot_freed_by_us = 0;   // (ours, not #727's: the jumps with no loading screen, the unseen swaying draws placed from their last capture, the bottom levels we freed and built again)
    std::unordered_map<Geo, uint64_t, GeoHash> freed_at;   // (the geometries our passes freed, and the frame: a build of one is a thrash)
    std::unordered_map<uint64_t, uint32_t> swap_coarser_by_program;   // (ours: the copies kept for a coarser replacer, by program)
    std::unordered_map<uint64_t, uint32_t> swap_by_program;
    uint64_t st_gone = 0, st_gone_proof = 0, st_gone_spared = 0;   // (ours, not #727's: remembered copies let go as replaced by the game since the last line, and by program)
    std::unordered_map<uint64_t, uint32_t> gone_by_program;
    std::unordered_set<uint64_t> cloth_keys;   // (ours, not #727's: the programs the cloth capture takes: their kept copies (the static shadow map's, the remembered ones) are not placed)
    uint64_t st_bound[inst::bound::kReasons]{};   // (ours, not #727's: remembered slots let go by the store's bounds since the last status line, by reason)
    uint64_t bound_hold = 0;                      // (the store's tick before which no remembered model takes a slot again: a pass let go for the bottom levels or the video memory)
    uint64_t blas_budget = 0;                     // (the bottom levels' budget in bytes, from scene_present)
    uint64_t bound_warned = 0;                    // (the frame of the last WARNING line)
    uint64_t tables_refused_seen = 0;             // (what the bindless and the residuals' tables had refused at the last pass)
    inst::bound::TableGuard table_guard;          // (the table rule's memory: it fired, and whether that helped)
    std::unordered_map<uint64_t, Blas> skins;   // (the skinned draws' own, by geometry and which draw of it in the frame)
    // (a skinned geometry's objects, their keys in `skins`; and the draw each was last drawn by, to place it out of view)
    std::unordered_map<uint64_t, std::vector<uint64_t>> skin_keys;
    std::unordered_map<uint64_t, Note> skin_notes;
    uint64_t skin_serial = 0, st_skin_kept = 0;
    uint64_t blas_bytes = 0;
    VkBuffer arena = VK_NULL_HANDLE;            // (the frame's skinned vertices, three floats each)
    VmaAllocation arena_memory = nullptr;
    uint64_t arena_address = 0, arena_bytes = 0;
    VkPipeline skin = VK_NULL_HANDLE;
    VkPipelineLayout skin_layout = VK_NULL_HANDLE;
    bool skin_tried = false;
    std::unordered_map<Geo, Strip, GeoHash> strips;   // (the terrain's strips as triangle lists)
    VkPipeline terrain = VK_NULL_HANDLE;
    VkPipelineLayout terrain_layout = VK_NULL_HANDLE;
    bool terrain_tried = false;
    VkSampler linear = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, Material> geo_material;   // (by geometry: its material's slot)
    // (by geometry and object block: a tinted draw's slot, the green rupee's apart from the blue one's of the same model)
    std::unordered_map<uint64_t, uint32_t> object_material;
    std::unordered_map<uint32_t, uint32_t> tex_slot;       // (by texture id: the slot its mean is in)
    std::unordered_map<uint64_t, uint32_t> tint_slot;      // (by texture id and tint: a tinted mean's slot)
    std::vector<MeanJob> mean_jobs;
    std::vector<EmissionJob> emission_jobs;
    struct EmissionLast {
        float scale[3];
        uint64_t frame;
    };
    std::unordered_map<uint32_t, EmissionLast> emission_last;   // (by material slot: what its record was last written from)
    // (ours, not #727's: a window program's geometry has a slot of its own whose emission record says alpha 3, "a glowing class that is on now and has no mean of its own", rgb the class's upper bound,
    // or 0: the path mode measures the glow from the game's colour there; written directly, by window_emission)
    struct WindowSlot {
        uint32_t slot = 0;
        uint64_t program = 0, frame = 0;
        bool on = false;
        float bound[3]{};
    };
    std::unordered_map<uint64_t, WindowSlot> window_slots;   // (by geometry)
    struct SpriteGpuJob {   // (ours, not #727's: a flip-book flame sprite's emission job: its record's slot, the flame's texture array and the push constants of rt_flame_emit.comp)
        uint32_t slot = 0;
        nvn_tex tex{};
        nvn_view view{};
        bool has_view = false;
        float push[20]{};
    };
    std::vector<SpriteGpuJob> sprite_jobs;
    VkPipeline flame_emit = VK_NULL_HANDLE;
    VkPipelineLayout flame_emit_layout = VK_NULL_HANDLE;
    bool flame_emit_tried = false;
    uint64_t sprite_jobs_told = 0;
    std::vector<std::pair<uint32_t, std::array<float, 4>>> emission_direct;   // (slot, record)
    std::unordered_map<uint32_t, uint64_t> emission_on;        // (ours, not #727's: by material slot: the frame a draw of its owner last said the glow is on: a draw that says off while another said on within 120 frames is not believed, as the weaker draw is not)
    std::unordered_map<uint32_t, uint64_t> emission_program;   // (ours, not #727's: by material slot: the program whose glow it is, for the status line)
    std::unordered_map<uint32_t, EmissionJob> emission_job_last;   // (ours, not #727's: by material slot: the job that wrote it, so that a glow that goes off is written as zero with the same texture)
    std::unordered_map<uint32_t, uint64_t> emission_owner;      // (by material slot: the geometry whose glow it holds)
    std::unordered_map<uint64_t, float> glow_falloff;           // (glow_falloff's, by geometry, point and radius)
    VkPipeline emission = VK_NULL_HANDLE;
    VkPipelineLayout emission_layout = VK_NULL_HANDLE;
    bool emission_tried = false;
    uint64_t st_emission = 0;
    std::unordered_map<uint32_t, MeanJob> slot_mean;            // (by material slot: the mean asked for it, its texture)
    std::vector<GroundJob> ground_jobs;
    GroundJob ground_known{};    // (the ground's albedo array and its ids' layers, one for every patch: from the first lit
    bool ground_seen = false;    // draw that samples the array, c47fca91e9571382's; most patches' programs sample the map alone)
    std::unordered_map<uint32_t, uint32_t> ground_slot;   // (by a terrain patch's map's texture id: its material's slot)
    VkPipeline ground = VK_NULL_HANDLE;
    VkPipelineLayout ground_layout = VK_NULL_HANDLE;
    bool ground_tried = false;
    uint32_t materials_next = 1;
    VkBuffer materials = VK_NULL_HANDLE;
    VmaAllocation materials_memory = nullptr;
    VkPipeline mean = VK_NULL_HANDLE, mean_array = VK_NULL_HANDLE;
    VkPipelineLayout mean_layout = VK_NULL_HANDLE;
    bool mean_tried = false;
    VkSampler mips = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, MeshEntry> meshes;   // (the mesh draws' own)
    std::unordered_map<uint64_t, uint32_t> mesh_nth;
    uint64_t native_pk = 0;   // (a native mesh draw's key whose capture was asked for: its draw's number is counted when it ran or not)
    bool native_pending = false;
    std::vector<MeshDraw> mesh_draws;                 // (this frame's, captured)
    bool mesh_pending = false;                        // (the draw being recorded is one to capture: scene_after_draw does)
    uint32_t mesh_uv = 0, mesh_tex = 0;               // (and, a card's: its texture coordinates' word in a record, its alpha texture's handle)
    bool mesh_ccw = false;                            // (its front face is counter-clockwise)
    bool mesh_cascade = false;                        // (it is one of a sun's cascade: by that pass's camera, mesh_block)
    uint64_t mesh_block = 0;
    std::vector<uint64_t> cascade_blocks;             // (the frame's cascades' camera blocks, in their order)
    uint64_t st_mesh_cascade = 0;
    bool mesh_shape = false;                          // (or no texture: a leaf's shape from the coordinates alone, against mesh_threshold)
    float mesh_threshold = 0.5f;
    VkPipeline omm_shape = VK_NULL_HANDLE;
    VkBuffer omm_arena = VK_NULL_HANDLE, omm_scratch = VK_NULL_HANDLE;
    VmaAllocation omm_arena_memory = nullptr, omm_scratch_memory = nullptr;
    uint64_t omm_arena_address = 0, omm_arena_bytes = 0, omm_arena_used = 0, omm_scratch_address = 0, omm_scratch_bytes = 0;
    VkPipeline omm = VK_NULL_HANDLE;
    VkPipelineLayout omm_layout = VK_NULL_HANDLE;
    bool omm_tried = false;
    uint64_t st_cards = 0;
    VkPipeline cut = VK_NULL_HANDLE;                  // (the alpha-tested models' opacity: rt_scene_cut.comp)
    VkPipeline holes = VK_NULL_HANDLE;                // (the terrain's holes: the same built with HOLES)
    uint64_t st_holes = 0;
    VkPipelineLayout cut_layout = VK_NULL_HANDLE;
    VkSampler repeat = VK_NULL_HANDLE;
    struct Placed {                                   // (the last top level's instances, for the debug picture's "what covers this")
        uint64_t program;
        int32_t count;
        uint8_t mask;
        char kind;
        float m[12];
    };
    std::vector<Placed> placed_now;
    uint64_t st_cut = 0, st_cut_built = 0;            // (cutout instances whose bottom level has a micromap; micromaps built)
    VkBuffer mesh_arena = VK_NULL_HANDLE;
    VmaAllocation mesh_arena_memory = nullptr;
    uint64_t mesh_arena_address = 0, mesh_arena_bytes = 0, mesh_arena_used = 0;
    // (the transform feedback captures: a frame's clip positions, 16 bytes a corner after 32 of header a draw)
    VkBuffer xfb = VK_NULL_HANDLE;
    VmaAllocation xfb_memory = nullptr;
    uint64_t xfb_address = 0, xfb_bytes = 0, xfb_used = 0;
    bool xfb_tried = false;
    struct XfbPending {
        bool on = false, begun = false;
        uint64_t pk = 0, at = 0;   // (its draw's key; where its capture is in the buffer)
        uint64_t prog = 0, shape = 0;   // (ours, not #727's: a swaying draw's program, and the shape of its index stream; its pk then holds its place too, so the same banner has the same entry whatever the draws' order)
        uint32_t corners = 0;
        float vp[16]{};            // (its pass's view-projection, row major)
        bool ccw = false;
        bool leaf = false;         // (a falling leaf's, leaf_note)
        uint64_t leaf_cut = 0;
        bool cloth = false, cloth_cascade = false;   // (ours, not #727's: a draw whose vertex stage moves the position by a sine of a uniform, xfb_cloth_note; a sun cascade's or the pre-pass's)
        Note note;                                     // (the note the draw's rest shape would have had: its cut-out, fade, material, class and hit record, placed with the captured bottom level)
    };   // (one a thread: xfb_pending, before xfb_note)
    struct XfbModule {
        VkShaderModule module = VK_NULL_HANDLE;
        uint64_t retry = 0;        // (0: asked of the program cache, not answered yet; else the frame to ask again)
        bool done = false;
    };
    std::unordered_map<uint64_t, XfbModule> xfb_modules;   // (by program key and variant: its vertex stage with the position captured)
    std::mutex xfb_mu;
    bool xfb_scanning = false;
    std::unordered_set<uint64_t> xfb_told;   // (the programs taken this way, each said once)
    // (the vertex stages of programs translated in this run that may be captured, by program key and variant, until asked
    // for: scene_program_translated. At most kXfbFresh of them, the oldest let go)
    std::unordered_map<uint64_t, std::vector<uint32_t>> xfb_fresh;
    std::deque<uint64_t> xfb_fresh_order;
    uint64_t st_xfb = 0, st_xfb_dropped = 0;
    VkBuffer mesh_counts = VK_NULL_HANDLE;            // (each mesh draw's count, written by the GPU, read here)
    VmaAllocation mesh_counts_memory = nullptr;
    uint32_t* mesh_counts_map = nullptr;
    uint64_t mesh_counts_address = 0;
    blas_compact::Compactor compactor;   // (ours, not #727's: blascompact=1)
    VkQueryPool compact_pool = VK_NULL_HANDLE;
    struct CompactDest {
        VkAccelerationStructureKHR as = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        uint64_t address = 0, bytes = 0;
    };
    std::unordered_map<uint64_t, Blas*> compact_blas;        // (the compaction's id -> the bottom level: erased by drop_blas)
    std::unordered_map<uint64_t, CompactDest> compact_dest;   // (the destinations of copies recorded, until swapped in or given up)
    cloth_keep::SlotPool mesh_pool;   // (ours, not #727's: the mesh slots, given back when a swaying draw's entry expires or is given up for room)
    uint64_t st_noslot = 0, st_cloth_expired = 0, st_cloth_evicted = 0, st_cloth_swapped = 0, tot_noslot = 0, tot_cloth_evicted = 0, tot_cloth_expired = 0, tot_cloth_swapped = 0;
    VkPipeline mesh = VK_NULL_HANDLE;
    VkPipelineLayout mesh_layout = VK_NULL_HANDLE;
    bool mesh_tried = false;
    uint64_t st_mesh = 0, st_mesh_tris = 0, st_mesh_cap = 0, st_foliage = 0, st_mesh_kept = 0;
    uint64_t st_native_asked = 0, st_native_dropped = 0;   // (native mesh draws whose fallback was asked to run, and those it did not)
    std::atomic<int> debug_now{-1};      // (the debug picture's view and mask as RX_VK_RT_DEBUG_FILE last said; -1: the environment's)
    std::atomic<uint32_t> debug_mask{0xff};
    std::atomic<bool> debug_shared_view{false};
    std::atomic<int> cutout_rule{-1};    // (RX_VK_RT_DEBUG_FILE's third word, a test: RX_VK_RT_CUTOUT while the game runs)
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    VkBuffer tlas_buffer = VK_NULL_HANDLE;
    VmaAllocation tlas_memory = nullptr;
    uint64_t tlas_bytes = 0, tlas_scratch = 0;
    uint32_t tlas_capacity = 0;      // (instances it was sized for)
    VkBuffer instances = VK_NULL_HANDLE;
    VmaAllocation instances_memory = nullptr;
    uint64_t instances_address = 0;
    uint32_t instances_capacity = 0;
    VkBuffer scratch = VK_NULL_HANDLE;
    VmaAllocation scratch_memory = nullptr;
    uint64_t scratch_address = 0, scratch_bytes = 0;
    uint64_t tlas_frame = ~0ull;     // (the frame the top level was last asked for)
    bool tlas_ok = false;
    uint32_t tlas_count = 0;
    std::vector<Dead> dead;          // (what work in flight may still use: freed a few frames on)
    // the debug picture
    VkPipeline debug = VK_NULL_HANDLE;
    VkPipelineLayout debug_layout = VK_NULL_HANDLE;
    bool debug_tried = false;
    VkSampler point = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkImageView> views;   // (by image, level, layer: the depth to sample, the colour to store)
    uint64_t views_gen = 0;
    VkBuffer counters = VK_NULL_HANDLE;
    VmaAllocation counters_memory = nullptr;
    uint32_t* counters_map = nullptr;
    uint32_t counters_last[8]{};
    uint64_t debug_frames = 0;
    // statistics (since the last status line)
    uint64_t frames = 0;             // (frames a top level was built in, since the start)
    uint64_t st_frames = 0, st_notes = 0, st_instances = 0, st_built = 0, st_rebuilt = 0, st_evicted = 0, st_waiting = 0;
    uint64_t st_tris = 0, st_skins = 0, st_skin_tris = 0, st_terrain = 0, st_terrain_tris = 0;
    uint64_t st_masks[3]{};   // (instances placed: opaque, cutout, skinned)
    uint64_t st_offview = 0;  // (and those only a sun cascade drew: outside the camera's view)
    uint64_t st_leaves = 0;   // (falling leaves' draws captured, leaf_note)
    // (the falling leaves: their captured triangles in an arena of their own, kept for the next frame's top level (they are
    // drawn after this frame's is built), and each leaf quad's opacity micromap, made once from the quad's coordinates and
    // its texture's alpha, every captured triangle pointing at its quad's triangle (leaf_index: 0, 1, 0, 1, ...))
    VkBuffer leaf_arena = VK_NULL_HANDLE;
    VmaAllocation leaf_arena_memory = nullptr;
    uint64_t leaf_arena_address = 0, leaf_arena_bytes = 0, leaf_arena_used = 0;
    bool leaf_tried = false;
    std::vector<MeshDraw> leaf_late, leaf_now;   // (captured this frame, for the next; captured the frame before, for this one)
    struct LeafCut {
        Cut c;
        uint64_t ibuf = 0;
        uint32_t itype = 2, prims = 0, base_vertex = 0;
        VkMicromapEXT mm = VK_NULL_HANDLE;
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        uint64_t scratch = 0, retry = 0;
        bool built = false;
    };
    std::unordered_map<uint64_t, LeafCut> leaf_cuts;
    VkBuffer leaf_index = VK_NULL_HANDLE;
    VmaAllocation leaf_index_memory = nullptr;
    uint64_t leaf_index_address = 0;
    bool leaf_index_filled = false;
    uint64_t st_carried = 0;  // (draws carried from the frame before)
    uint64_t st_stale = 0;    // (kept notes let go: their streams written since noted, since the start)
    uint32_t gone_last = 0;   // (and in the frame before)
    uint64_t gap_from = 0;    // (the camera's last scene before the latest frames with none (a loading screen; the static
                              // shadow map's draws may come in them): what was noted by then is the area before's)
    uint64_t scene_frame = 0; // (the last frame the camera's scene was drawn in)
    uint64_t gap_at = 0;      // (the first frame after the latest frames with none)
    uint64_t gap_stale = 0;   // (statics noted before them let go since, their streams written: another area loaded there)
    uint64_t st_mat[7]{};     // (materials: lit draws asked, known, no textures, held off, looked up, means asked, means taken)
    uint64_t st_reasons[R_COUNT]{};
    uint64_t st_cascade_left[R_COUNT]{};              // (draws of the sun's cascades left out, by reason: casters the rays lack)
    std::unordered_set<uint64_t> cascade_left_keys;   // (their programs, each said once)
    int64_t st_ns = 0, st_note_ns = 0;
    uint64_t st_note_frames = 0;
    uint64_t presents = 0;
    cost::Acc cost;   // (ours, not #727's: RX_VK_RT_COST's period)
    // diagnostics
    bool log_frame = false;          // (this frame's candidates are logged: RX_VK_RT_SCENE_LOG)
    bool log_done = false;
    int lit_logged = 0;
    bool log_force = false, log_asked = false;   // (RX_VK_RT_DEBUG_FILE said "log": the next frame is logged, once)
    std::unordered_set<uint64_t> spv_keys;
};
State& st() {
    static State& s = *new State;   // (never destroyed: the process leaves with the device alive, as vk_temporal.cpp's)
    return s;
}

void later(State& S, std::function<void()> f) { S.dead.push_back({texture_frame_no(), std::move(f)}); }
void free_dead(State& S) {
    const uint64_t now = texture_frame_no();
    for (size_t i = 0; i < S.dead.size();) {
        if (now - S.dead[i].frame > 8) {   // (the recordings of 8 presents ago are done: the GPU-bound wait keeps the replay within a few)
            S.dead[i].free();
            S.dead[i] = std::move(S.dead.back());
            S.dead.pop_back();
        } else {
            i++;
        }
    }
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo da{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    da.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &da);
}
/// A range of guest memory as this recording binds it (the pool, or its mirror), by its device address; 0: in no pool
uint64_t guest_address(uint64_t gpu, uint64_t size) {
    const BufferRef r = gpu_buffer_bind(gpu, size, false);
    if (!r) return 0;
    const uint64_t base = address_of(r.buffer);
    return base ? base + r.offset : 0;
}
uint64_t guest_of(uint64_t gpu) { return gpu < (1ull << 40) ? gpu : host->gpu_guest(gpu); }

/// (ours, not #727's) A copy's destination given up: destroyed after the frames in flight
void compact_discard_destination(State& S, uint64_t id) {
    const auto it = S.compact_dest.find(id);
    if (it == S.compact_dest.end()) return;
    const State::CompactDest d = it->second;
    S.compact_dest.erase(it);
    later(S, [d] {
        as_destroy(dev.device, d.as, nullptr);
        destroy_buffer(d.buffer, d.memory);
    });
}

void drop_blas(State& S, Blas& b) {
    if (b.cid) {   // (ours, not #727's: let go while the compaction has it: what was pending is void, a copy in flight is let to finish and its destination destroyed)
        const blas_compact::Cancel c = S.compactor.dropped(b.cid, texture_frame_no());
        if (c.discard_destination) compact_discard_destination(S, b.cid);
        S.compact_blas.erase(b.cid);
        b.cid = 0;
    }
    b.compact_flag = false, b.compacted = false;
    if (!b.as) return;
    if (inst::active()) inst::store().bottom_changed(&b, true);   // (ours, not #727's: its slots in the instance store are inactive until written again)
    const VkAccelerationStructureKHR as = b.as;
    const VkBuffer buffer = b.buffer;
    const VmaAllocation memory = b.memory;
    later(S, [as, buffer, memory] {
        as_destroy(dev.device, as, nullptr);
        destroy_buffer(buffer, memory);
    });
    S.blas_bytes -= b.bytes;
    b.as = VK_NULL_HANDLE, b.buffer = VK_NULL_HANDLE, b.memory = nullptr, b.address = 0, b.bytes = 0, b.built = 0;
    if (b.mm) {
        const VkMicromapEXT mm = b.mm;
        const VkBuffer mb = b.mm_buffer;
        const VmaAllocation mo = b.mm_memory;
        later(S, [mm, mb, mo] {
            mm_destroy(dev.device, mm, nullptr);
            destroy_buffer(mb, mo);
        });
        b.mm = VK_NULL_HANDLE, b.mm_buffer = VK_NULL_HANDLE, b.mm_memory = nullptr;
    }
}

/// An acceleration structure of that size in a buffer of its own
bool make_as(VkAccelerationStructureTypeKHR type, uint64_t size, VkAccelerationStructureKHR& as, VkBuffer& buffer, VmaAllocation& memory,
             uint64_t* address) {
    if (!create_device_buffer(size, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              buffer, memory))
        return buffer = VK_NULL_HANDLE, memory = nullptr, false;
    VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = buffer, ci.size = size, ci.type = type;
    if (as_create(dev.device, &ci, nullptr, &as) != VK_SUCCESS) {
        destroy_buffer(buffer, memory);
        return as = VK_NULL_HANDLE, buffer = VK_NULL_HANDLE, memory = nullptr, false;
    }
    if (address) {
        VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
        ai.accelerationStructure = as;
        *address = as_address(dev.device, &ai);
    }
    return true;
}

/// The triangles of g as a build's geometry (the addresses: 0 for the size query)
VkAccelerationStructureGeometryKHR geometry_of(const Geo& g, uint64_t vertices, uint64_t indices) {
    VkAccelerationStructureGeometryKHR geo{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    geo.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    geo.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& t = geo.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = g.half ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = vertices ? vertices + g.pos : 0;
    t.vertexStride = g.stride;
    t.maxVertex = (uint32_t)std::min<uint64_t>(g.vsize / g.stride, UINT32_MAX) - 1;
    t.indexType = g.itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
    t.indexData.deviceAddress = indices;
    return geo;
}

// ---- the camera ---------------------------------------------------------------------------------------------------------
/// The draw's camera when its vertex stage's uniform buffer 3 is one for a target of that size (vk_temporal.cpp's rule: the
/// view at 0, 3 x 4; the view-projection at 0x30; the projection's w row (0, 0, -1, 0) at 0xa0; the target's size at 0x120)
bool camera_of(State& S, const NvnState& s, const DrawTargets& at) {
    const nvn_p_bind_buf& u = s.ubo[0][0];
    if (!u.addr || u.size < 0x230) return false;
    const uint64_t gen = ub_generation();
    if (u.addr == S.cam_addr && gen == S.cam_gen && at.width == S.cam_w && at.height == S.cam_h) return S.cam_ok;
    S.cam_addr = u.addr, S.cam_gen = gen, S.cam_w = at.width, S.cam_h = at.height, S.cam_ok = false;
    float c[0x128 / 4];
    if (!ub_read(u.addr, c, sizeof c)) return false;
    if (c[0x120 / 4] != (float)at.width || c[0x124 / 4] != (float)at.height || c[0xa0 / 4] != 0.0f || c[0xa4 / 4] != 0.0f ||
        c[0xa8 / 4] != -1.0f || c[0xac / 4] != 0.0f)
        return false;
    Camera& k = S.cam_read;
    std::memcpy(k.vp, c + 0x30 / 4, sizeof k.vp);
    for (int i = 0; i < 3; i++) k.eye[i] = -(c[i] * c[3] + c[4 + i] * c[7] + c[8 + i] * c[11]);   // (-R^T t of the view)
    k.width = at.width, k.height = at.height, k.valid = true;
    return S.cam_ok = true;
}

bool invert4(const float* m, float* out) {
    double a[4][8];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) a[r][c] = m[r * 4 + c], a[r][4 + c] = r == c ? 1.0 : 0.0;
    for (int i = 0; i < 4; i++) {
        int best = i;
        for (int r = i + 1; r < 4; r++)
            if (std::fabs(a[r][i]) > std::fabs(a[best][i])) best = r;
        if (std::fabs(a[best][i]) < 1e-30) return false;
        if (best != i)
            for (int c = 0; c < 8; c++) std::swap(a[i][c], a[best][c]);
        const double d = a[i][i];
        for (int c = 0; c < 8; c++) a[i][c] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == i) continue;
            const double f = a[r][i];
            if (f != 0.0)
                for (int c = 0; c < 8; c++) a[r][c] -= f * a[i][c];
        }
    }
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) out[r * 4 + c] = (float)a[r][4 + c];
    return true;
}

// ---- the draws ----------------------------------------------------------------------------------------------------------
nvn_va_st attr(const NvnState& s, int i) { return *reinterpret_cast<const nvn_va_st*>(&s.vattr[i]); }

/// vk_draw.cpp skin_check's test: a draw whose vertices are skinned with a bone palette (the vertex stage's uniform buffer 6,
/// 3 x 4 matrices; joints at attribute 6). Its object block's matrix is not used: the bones place it, and the origin
/// -1: not skinned; else the vertex stage's uniform buffer that is the palette: 3 (c6) for most, 4 (c7) for the programs with a
/// block more before it (a6d37b703547222a and its like: Link's hair and what the wind also moves, whose c6 is the wind's and
/// whose sway along the normal is not followed here: they are placed as their bones alone have them)
int skinned(const NvnState& s) {
    if (s.nvattr < 7) return -1;
    const uint32_t j = attr(s, 6).fmt;
    if (j != NVN_FORMAT_RGBA16UI && j != NVN_FORMAT_RGBA8UI && j != NVN_FORMAT_R8UI && j != NVN_FORMAT_R16UI && j != NVN_FORMAT_RG8UI) return -1;
    for (int slot : {3, 4}) {
        const nvn_p_bind_buf& bones = s.ubo[0][slot];
        if (bones.addr && bones.size >= 48 && bones.size % 48 == 0) return slot;
    }
    return -1;
}

/// Its layout as skin_check reads it (the weights at attributes 4 and 5, the joints at 6 and 7, all in stream 0): four
/// influences a set (RGBA8 weights, RGBA16UI or RGBA8UI joints), a second set of one (R8, R8UI or R16UI: Link's fifth
/// bone) or two (RG8, RG8UI), or one joint with no weight (a rigid model on one bone). False: a layout not known
bool skin_layout(const NvnState& s, int slot, Skin& k) {
    const nvn_va_st pos = attr(s, 0);
    if (pos.stream != 0) return false;
    const nvn_p_bind_buf& bones = s.ubo[0][slot];
    k.bones = bones.addr, k.nbones = (uint32_t)std::min<uint64_t>(bones.size / 48, 280);
    k.formats = pos.fmt == NVN_FORMAT_RGBA16F ? dlss_actor::kHalfPosition : 0;
    for (int set = 0; set < 2 && 6 + set < s.nvattr; set++) {
        const nvn_va_st w = attr(s, 4 + set), j = attr(s, 6 + set);
        if (set == 1 && w.fmt == NVN_FORMAT_R8 && (j.fmt == NVN_FORMAT_R8UI || j.fmt == NVN_FORMAT_R16UI) && !w.stream && !j.stream) {
            k.formats |= dlss_actor::kSingle << set;
            if (j.fmt == NVN_FORMAT_R8UI) k.formats |= dlss_actor::kByteJoints << set;
            k.weights[set] = w.offset, k.joints[set] = j.offset, k.sets = set + 1;
            break;
        }
        if (set == 0 && !w.fmt && (j.fmt == NVN_FORMAT_R8UI || j.fmt == NVN_FORMAT_R16UI) && !j.stream) {
            k.formats |= (dlss_actor::kSingle | dlss_actor::kNoWeight) << set;
            if (j.fmt == NVN_FORMAT_R8UI) k.formats |= dlss_actor::kByteJoints << set;
            k.weights[set] = 0, k.joints[set] = j.offset, k.sets = set + 1;
            break;
        }
        if (w.fmt == NVN_FORMAT_RG8 && j.fmt == NVN_FORMAT_RG8UI && !w.stream && !j.stream) {
            k.formats |= (dlss_actor::kPair | dlss_actor::kByteJoints) << set;
            k.weights[set] = w.offset, k.joints[set] = j.offset, k.sets = set + 1;
            continue;
        }
        if (w.fmt != NVN_FORMAT_RGBA8 || (j.fmt != NVN_FORMAT_RGBA16UI && j.fmt != NVN_FORMAT_RGBA8UI) || w.stream || j.stream ||
            w.offset % 4 || j.offset % 4)
            break;
        if (j.fmt == NVN_FORMAT_RGBA8UI) k.formats |= dlss_actor::kByteJoints << set;
        k.weights[set] = w.offset, k.joints[set] = j.offset, k.sets = set + 1;
    }
    return k.sets > 0 && k.nbones > 0;
}

/// The vertices a draw reaches from its base vertex: its largest index + 1, read from its indices as submitted (0: unreadable,
/// or past its vertex stream)
uint32_t vertices_of(const Geo& g) {
    if (g.count <= 0 || g.count > (1 << 22)) return 0;
    std::vector<uint8_t> idx((size_t)g.count << g.itype);
    if (!memory_read_as_submitted(g.ibuf, idx.data(), idx.size())) return 0;
    uint32_t hi = 0;
    if (g.itype == 1) {
        const uint16_t* q = (const uint16_t*)idx.data();
        for (int i = 0; i < g.count; i++) hi = std::max<uint32_t>(hi, q[i]);
    } else {
        const uint32_t* q = (const uint32_t*)idx.data();
        for (int i = 0; i < g.count; i++) hi = std::max(hi, q[i]);
    }
    if (((uint64_t)g.base_vertex + hi + 1) * g.stride > g.vsize) return 0;
    return hi + 1;
}

bool make_skin(State& S) {
    if (S.skin_tried) return S.skin != VK_NULL_HANDLE;
    S.skin_tried = true;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(SkinPush)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.skin_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_SKIN_COMP_SPV, mi.pCode = RT_SCENE_SKIN_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.skin_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.skin) != VK_SUCCESS) S.skin = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    static const uint64_t arena_want = (uint64_t)std::clamp(env_int("RX_VK_RT_ARENA_MB", 16), 1, 1024) << 20;
    if (S.skin && create_device_buffer(arena_want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                                       S.arena, S.arena_memory, true))
        S.arena_address = address_of(S.arena), S.arena_bytes = arena_want;
    else
        S.skin = VK_NULL_HANDLE, S.arena = VK_NULL_HANDLE;
    logf("vk: rt scene: the skinned draws' pipeline and their %llu MB of vertices %s", (unsigned long long)(arena_want >> 20),
         S.skin ? "ready" : "not made: the characters are left out");
    return S.skin != VK_NULL_HANDLE;
}

// ---- the terrain --------------------------------------------------------------------------------------------------------
uint32_t stage_cbuf_word_of(const NvnState& s, const Stage& st, uint32_t index, uint32_t offset) {
    return stage_cbuf_word(s, st, index, offset);
}

/// A terrain patch's draw (shaders/rt_scene_terrain.comp has the vertex stage's rule): a triangle strip over the shared grid
/// of RG32F vertices, the base instance its level of detail; T, the terrain's block, and Q, the patch's, are the vertex
/// stage's two last uniform buffers (c7 and c8 in most programs, c6 and c7 in some: found from the stage's own list); the
/// height texture is its first 2D one. What the shader needs of them is read here, as the draw has them
bool terrain_note(const NvnState& s, const Program& p, const DrawArgs& d, Note& n) {
    if (d.instances != 1 || (d.itype != 1 && d.itype != 2) || d.count < 3 || d.count > (1 << 20) || d.base_vertex < 0 || !d.ibuf ||
        d.ibuf % ((uint64_t)1 << d.itype) || s.nvattr < 1 || d.base_instance < 0 || d.base_instance > 64)
        return false;
    const nvn_va_st pos = attr(s, 0);
    const uint32_t stream = pos.stream & 15, stride = s.vstream[stream].stride;
    const uint64_t vbuf = s.vbuf[stream].address, vsize = s.vbuf[stream].size;
    if (pos.fmt != NVN_FORMAT_RG32F || !vbuf || stride < 8 || stride % 4 || pos.offset % 4 || vbuf % 4 || s.vstream[stream].divisor ||
        vsize < stride)
        return false;
    const Stage* vs = nullptr;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 0) vs = &st;
    if (!vs) return false;
    uint32_t q = 0;
    for (const auto& cb : vs->info.constant_buffer_descriptors) q = std::max(q, cb.index);
    // (only the vertex stages that sample the height alone: the ones with more textures (cdb975dedeb23564, 07d2f27237e850db
    // and their like, a few small patches a frame) place their vertices by another rule, and taken by this one stood as walls
    // across Hyrule Field)
    const Shader::TextureDescriptor* td = vs->info.texture_descriptors.size() == 1 ? &vs->info.texture_descriptors[0] : nullptr;
    if (q < 5 || q > 18 || !td || td->type != Shader::TextureType::Color2D) return false;
    const nvn_p_bind_buf& T = s.ubo[0][q - 4];
    const nvn_p_bind_buf& Q = s.ubo[0][q - 3];
    const uint64_t level = ((uint64_t)d.base_instance + 16) << 4;
    float tf[11], lv[3], qf[28];
    if (!T.addr || T.size < level + 4272 || !Q.addr || Q.size < sizeof qf || !ub_read(T.addr, tf, sizeof tf) ||
        !ub_read(T.addr + level + 4260, lv, sizeof lv) || !ub_read(Q.addr, qf, sizeof qf))
        return false;
    for (float f : tf)
        if (!std::isfinite(f)) return false;
    for (float f : qf)
        if (!std::isfinite(f)) return false;
    if (!std::isfinite(lv[0]) || !std::isfinite(lv[2])) return false;
    const uint32_t handle = stage_cbuf_word_of(s, *vs, td->cbuf_index, td->cbuf_offset);
    if (!(handle & 0xFFFFF)) return false;
    TerrainPush& t = n.t;
    t = {};
    for (int i = 0; i < 4; i++) t.place[i] = qf[i], t.corners[i] = qf[12 + i];
    t.uv[0] = qf[24], t.uv[1] = qf[26], t.uv[2] = qf[27], t.uv[3] = qf[16] * 0.5f;
    t.eye[0] = tf[8], t.eye[1] = tf[9], t.eye[2] = tf[10];
    // (9be36373b6c47567's vertex stage, a layer drawn 5 cm under the ground, adds this to the height)
    t.eye[3] = p.codes[0] == 0xd1d1a84311b024bbull ? -0.05f : 0.0f;
    t.morph[0] = qf[6], t.morph[1] = qf[7], t.morph[2] = lv[0], t.morph[3] = lv[2];
    t.height[0] = tf[1], t.height[1] = tf[5];
    n.terrain = true, n.tex = handle, n.restart = s.restart ? s.restart_index : 0xffffffffu;
    n.g.vbuf = vbuf, n.g.vsize = vsize, n.g.ibuf = d.ibuf, n.g.stride = stride, n.g.pos = pos.offset;
    n.g.count = d.count, n.g.base_vertex = d.base_vertex, n.g.itype = (uint8_t)d.itype, n.g.half = 2;   // (2: a strip of the grid)
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    std::memcpy(n.m, identity, sizeof n.m);
    n.program = p.key;
    return true;
}

/// The strip's triangles as a list of 32-bit indices in a buffer of ours (a bottom level takes lists only), made once a
/// strip from its indices as submitted; the vertices it reaches from its base vertex
bool strip_make(const Geo& g, uint32_t restart, Strip& sp) {
    std::vector<uint8_t> raw((size_t)g.count << g.itype);
    if (!memory_read_as_submitted(g.ibuf, raw.data(), raw.size())) return false;
    if (g.itype == 1 && restart != 0xffffffffu) restart &= 0xffff;
    std::vector<uint32_t> list;
    list.reserve((size_t)g.count * 3);
    uint32_t a = 0, b = 0, run = 0, hi = 0;
    for (int i = 0; i < g.count; i++) {
        uint32_t v = 0;
        std::memcpy(&v, raw.data() + ((size_t)i << g.itype), (size_t)1 << g.itype);
        if (v == restart) {
            run = 0;
            continue;
        }
        if (run >= 2 && a != b && b != v && a != v) {
            if (run & 1) list.push_back(b), list.push_back(a), list.push_back(v);   // (every other one turned: the strip's winding)
            else list.push_back(a), list.push_back(b), list.push_back(v);
        }
        hi = std::max(hi, v);
        a = b, b = v, run++;
    }
    if (list.empty() || ((uint64_t)g.base_vertex + hi + 1) * g.stride > g.vsize) return false;
    void* map = nullptr;
    const uint64_t bytes = list.size() * 4;
    if (!create_buffer(bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       true, sp.buffer, sp.memory, &map) || !map) {
        if (sp.buffer) destroy_buffer(sp.buffer, sp.memory);
        return sp.buffer = VK_NULL_HANDLE, false;
    }
    std::memcpy(map, list.data(), bytes);
    flush_mapped(sp.memory, bytes);
    sp.address = address_of(sp.buffer), sp.count = (uint32_t)list.size(), sp.vertices = hi + 1;
    return true;
}

bool make_terrain(State& S) {
    if (S.terrain_tried) return S.terrain != VK_NULL_HANDLE;
    S.terrain_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return false;
    const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 1, li.pBindings = &b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TerrainPush)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.terrain_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_TERRAIN_COMP_SPV, mi.pCode = RT_SCENE_TERRAIN_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.terrain_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.terrain) != VK_SUCCESS) S.terrain = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev.device, &si, nullptr, &S.linear) != VK_SUCCESS) S.linear = VK_NULL_HANDLE, S.terrain = VK_NULL_HANDLE;
    logf("vk: rt scene: the terrain patches' pipeline %s", S.terrain ? "ready" : "not made: the height field ground is left out");
    return S.terrain != VK_NULL_HANDLE;
}

// ---- the materials ------------------------------------------------------------------------------------------------------
bool is_srgb(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_SRGB: case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
    case VK_FORMAT_BC1_RGB_SRGB_BLOCK: case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: case VK_FORMAT_BC2_SRGB_BLOCK:
    case VK_FORMAT_BC3_SRGB_BLOCK: case VK_FORMAT_BC7_SRGB_BLOCK:
        return true;
    default:
        return f >= VK_FORMAT_ASTC_4x4_SRGB_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK && ((f - VK_FORMAT_ASTC_4x4_SRGB_BLOCK) % 2) == 0;
    }
}

/// A terrain patch's map: the fragment stage's first array texture with an R8G8B8A8_UNORM view (the lit stages' c2+0x40, the
/// pre-pass stage's one texture): red a material id a texel, 128 and over a hole. Its texture id (0: none), and as registered
uint32_t ground_map(const NvnState& s, const Stage& fs, nvn_tex* nt_out = nullptr, nvn_view* nv_out = nullptr, bool* has_out = nullptr) {
    for (const auto& td : fs.info.texture_descriptors) {
        if (td.type != Shader::TextureType::ColorArray2D) continue;
        const uint32_t handle = stage_cbuf_word(s, fs, td.cbuf_index, td.cbuf_offset);
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view)) continue;
        Texture* t = texture_get(&nt, true);
        VkFormat vf = VK_FORMAT_UNDEFINED;
        if (!t || !texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample, &vf) ||
            vf != VK_FORMAT_R8G8B8A8_UNORM)
            continue;
        if (nt_out) *nt_out = nt, *nv_out = nv, *has_out = has_view;
        return t->id;
    }
    return 0;
}

/// A lit draw of the ground (shaders/rt_scene_mean_ground.comp has the rule its fragment stage follows): the patch's material,
/// once a map: the ground's albedo array (its first array texture with an sRGB view), the map, and the layer of each id read
/// from the stage's uniform buffer 8
void ground_material(State& S, const NvnState& s, const Stage& fs) {
    static const bool on = env_int("RX_VK_RT_GROUND_MATERIAL", 1) != 0;
    GroundJob j{};
    const uint32_t map = on ? ground_map(s, fs, &j.map, &j.map_view, &j.map_has_view) : 0;
    if (!map || S.ground_slot.count(map)) return;
    bool found = false;
    for (const auto& td : fs.info.texture_descriptors) {
        if (td.type != Shader::TextureType::ColorArray2D) continue;
        const uint32_t handle = stage_cbuf_word(s, fs, td.cbuf_index, td.cbuf_offset);
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view)) continue;
        Texture* t = texture_get(&nt, true);
        VkFormat vf = VK_FORMAT_UNDEFINED;
        if (!t || !texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample, &vf) || !is_srgb(vf))
            continue;
        j.albedo = nt, j.albedo_view = nv, j.albedo_has_view = has_view, found = true;
        break;
    }
    if (found && (fs.info.constant_buffer_mask & (1u << 8))) {
        const uint32_t used = fs.info.constant_buffer_used_sizes[8];
        std::memset(j.table, 0, sizeof j.table);
        for (uint32_t id = 0; id < 124; id++) {
            const uint32_t at = 168 + 16 * id;
            if (at + 4 > used) break;
            const uint32_t w = stage_cbuf_word(s, fs, 8, at);
            float f;
            std::memcpy(&f, &w, 4);
            const uint32_t layer = std::isfinite(f) ? (uint32_t)std::clamp(std::nearbyint(f), 0.0f, 255.0f) : 0;
            j.table[id >> 2] |= layer << ((id & 3) * 8);
        }
        if (!S.ground_seen) {
            S.ground_known = j, S.ground_seen = true;
            logf("vk: rt scene: the ground's albedo array and its layers found (program's map #%u)", map);
        }
    } else {
        if (!S.ground_seen) return;
        const GroundJob mine = j;
        j = S.ground_known;
        j.map = mine.map, j.map_view = mine.map_view, j.map_has_view = mine.map_has_view;
    }
    if (S.materials_next >= kMaterials) return;
    const uint32_t used = fs.info.constant_buffer_used_sizes[8];
    j.slot = S.materials_next++;
    if (S.ground_slot.size() < 4) {   // (what the first maps' ids are taken to be)
        char line[600];
        int n = snprintf(line, sizeof line, "vk: rt scene: ground material slot %u, map #%u, buffer 8 used %u bytes, layers of ids 0-31:", j.slot, map, used);
        for (uint32_t id = 0; id < 32 && n < 560; id++) n += snprintf(line + n, sizeof line - n, " %u", (j.table[id >> 2] >> ((id & 3) * 8)) & 0xff);
        logf("%s", line);
    }
    S.ground_slot[map] = j.slot;
    S.ground_jobs.push_back(j);
}

/// A lit draw's glow, as the lanterns' program family has it (read from c012b5595725b5f1's fragment stage): a light inside
/// the object, not lit by the scene, added last to the output:
///   E = c5[106] * M * G * C,  C = c5[4j+32..34], j = c5[78];  G = falloff * c5[75] / clamp(c5[72], 0.01, 1)^2;
///   M = the material's texture k = c5[79], its red channel: k 0-5 the texture at c2+0x20 + 8k, k 6 at c2+0x68 (read from
///   9357fdc112e91bf3, the door lanterns'; 700c26a16fa2a79d the same). Where the program binds a screen buffer there (one
///   level: c012's 0x40 and 0x48) the game's mask is 0, so the mask must have a mip chain.
/// The falloff is the mean over the geometry's vertices of min(1, (c5[72] / d)^2), d their distance to the light's point
/// c5[56..58], times 0.5 for N.L (glow_falloff; RX_VK_RT_EMISSION_GAIN scales the result, 1 by default).
/// The family is told by its fragment stage: constant buffer 5 indexed at run time (the colour's table: used size 65536) and four material textures at c2+0x20..0x38. A record is written again when its colour changes by a tenth (the lanterns
/// flicker), at most every 8 frames. RX_VK_RT_EMISSION=0: none
float half_to_float(uint16_t h) {
    const uint32_t sign = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023;
    uint32_t u;
    if (e == 0) {
        const float f = (float)m / 16777216.0f;   // (a subnormal: m * 2^-24)
        std::memcpy(&u, &f, 4);
        u |= sign;
    } else if (e == 31) {
        u = sign | 0x7f800000u | (m << 13);
    } else {
        u = sign | ((e + 112) << 23) | (m << 13);
    }
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

/// (ours, not #727's) The sphere of a geometry in the world: its vertices (up to 64, evenly) through the matrix, the middle of their box and half its diagonal. False: they could not be read
bool geo_sphere(const Geo& g, const float* m, float c[3], float* radius) {
    const uint32_t unit = g.half ? 2 : 4;
    if (g.stride < 3 * unit || g.vsize < g.stride || g.vsize > (64ull << 20) || g.pos + 3 * unit > g.stride || g.count < 3 || !g.ibuf || g.itype < 1 || g.itype > 2) return false;
    // (the vertices of the DRAW's own triangles, up to 96 of its indices evenly: the bound stream may hold a whole batch of models, and a sphere of that would stand where every part of it stood)
    const uint32_t isz = 1u << g.itype, reads = std::min<uint32_t>(static_cast<uint32_t>(g.count), 96);
    const uint64_t verts = g.vsize / g.stride;
    std::vector<uint8_t> v(g.stride);
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    bool any = false;
    for (uint32_t k = 0; k < reads; k++) {
        const uint32_t at = reads == static_cast<uint32_t>(g.count) ? k : static_cast<uint32_t>(static_cast<uint64_t>(k) * (static_cast<uint32_t>(g.count) - 1) / (reads - 1));
        uint32_t index = 0;
        if (!memory_read_as_submitted(g.ibuf + static_cast<uint64_t>(at) * isz, &index, isz)) return false;
        if (isz == 2) index &= 0xffffu;
        const int64_t vi = static_cast<int64_t>(index) + g.base_vertex;
        if (vi < 0 || static_cast<uint64_t>(vi) >= verts) continue;
        if (!memory_read_as_submitted(g.vbuf + static_cast<uint64_t>(vi) * g.stride, v.data(), g.stride)) return false;
        float p[3], w[3];
        for (int k = 0; k < 3; k++) {
            if (g.half) {
                uint16_t h;
                std::memcpy(&h, &v[g.pos + 2 * k], 2);
                p[k] = half_to_float(h);
            } else {
                std::memcpy(&p[k], &v[g.pos + 4 * k], 4);
            }
        }
        for (int r = 0; r < 3; r++) w[r] = m[r * 4] * p[0] + m[r * 4 + 1] * p[1] + m[r * 4 + 2] * p[2] + m[r * 4 + 3];
        if (!std::isfinite(w[0] + w[1] + w[2])) continue;
        for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], w[k]), hi[k] = std::max(hi[k], w[k]);
        any = true;
    }
    if (!any) return false;
    float d2 = 0;
    for (int k = 0; k < 3; k++) c[k] = 0.5f * (lo[k] + hi[k]), d2 += (hi[k] - lo[k]) * (hi[k] - lo[k]);
    *radius = 0.5f * std::sqrt(d2);
    return true;
}

/// The glow's falloff over a geometry: the mean over its vertices (up to 4096 of them, evenly) of min(1, (radius / d)^2), d
/// the vertex's distance to the glow's point (c5[56..58]), in the model's units (the object's scale cancels: the game scales
/// the radius by it). A lantern's glass is near its point (about 1); a long string or a large plant mostly far (small).
/// Read once a geometry and point; -1: its vertices could not be read
float glow_falloff(State& S, const Geo& g, float radius, const float point[3]) {
    uint64_t key = GeoHash{}(g);
    for (int i = 0; i < 3; i++) key = mix(key, (uint64_t)(int64_t)std::llround(point[i] * 1000.0f));
    key = mix(key, (uint64_t)(int64_t)std::llround(radius * 10000.0f));
    if (const auto it = S.glow_falloff.find(key); it != S.glow_falloff.end()) return it->second;
    float result = -1;
    const uint32_t unit = g.half ? 2 : 4;
    if (g.stride >= 3 * unit && g.vsize >= g.stride && g.vsize <= (64ull << 20)) {
        const uint64_t count = g.vsize / g.stride, step = std::max<uint64_t>(1, count / 4096);
        std::vector<uint8_t> v(g.stride);
        double sum = 0;
        uint64_t n = 0;
        for (uint64_t i = 0; i < count; i += step) {
            if (!memory_read_as_submitted(g.vbuf + i * g.stride, v.data(), g.stride) || g.pos + 3 * unit > g.stride) break;
            float p[3];
            for (int k = 0; k < 3; k++) {
                if (g.half) {
                    uint16_t h;
                    std::memcpy(&h, &v[g.pos + 2 * k], 2);
                    p[k] = half_to_float(h);
                } else {
                    std::memcpy(&p[k], &v[g.pos + 4 * k], 4);
                }
            }
            const float d2 = (p[0] - point[0]) * (p[0] - point[0]) + (p[1] - point[1]) * (p[1] - point[1]) + (p[2] - point[2]) * (p[2] - point[2]);
            if (!std::isfinite(d2)) continue;
            sum += d2 <= radius * radius ? 1.0 : (double)radius * radius / d2;
            n++;
        }
        if (n) result = (float)(sum / n);
    }
    S.glow_falloff[key] = result;
    return result;
}

void emission_note(State& S, const NvnState& s, const Stage& fs, Material& material, uint64_t gh, const Geo& g, uint64_t program) {
    uint32_t slot = material.slot;
    static const bool on = env_int("RX_VK_RT_EMISSION", 1) != 0;
    static const float gain = getenv("RX_VK_RT_EMISSION_GAIN") ? (float)atof(getenv("RX_VK_RT_EMISSION_GAIN")) : 1.0f;
    if (!on || slot >= kMaterials || fs.info.constant_buffer_used_sizes[5] < 65536) return;
    const auto w = [&](uint32_t i) {
        const uint32_t u = stage_cbuf_word(s, fs, 5, i * 4);
        float f;
        std::memcpy(&f, &u, 4);
        return std::isfinite(f) ? f : 0.0f;
    };
    // (ours, not #727's: the raw radius word is used, not the clamped one: the falloff of the game's glow is computed with the word it has; a word of 0.01 or less is no glow, a clamp to 0.01 made it a
    // grey of 1 / 0.0001 x the falloff)
    const float kf = w(79), jf = w(78), intensity = w(106), radius_raw = w(72), radius = radius_raw, power = w(75);
    // (ours, not #727's: the raw words of each program's first draw told once, with whether the block is a default: the suspect grey records of the review (slots with radius 0.01) are settled by this line)
    {
        static std::mutex told_mu;
        static std::vector<uint64_t> told;
        std::lock_guard lk(told_mu);
        if (told.size() < 96 && std::find(told.begin(), told.end(), program) == told.end()) {
            told.push_back(program);
            const uint32_t jj = jf >= 0 && jf < 64 ? static_cast<uint32_t>(jf) : 0;
            logf("vk: rt scene: glow family program %016llx: raw words radius %g, intensity %g, power %g, colour %u = %g %g %g, mask %g (a default block: intensity 1, power 1, colour 1 1 1, whatever the radius)",
                 static_cast<unsigned long long>(program), radius_raw, intensity, power, jj, w(4 * jj + 32), w(4 * jj + 33), w(4 * jj + 34), kf);
        }
    }
    // (ours, not #727's: a glow that is off now (the game's time of day turns the words to 0) zeroes the record this geometry wrote: it was left at the night's value. Only a slot this geometry owns)
    const auto glow_off = [&] {
        const auto owner = S.emission_owner.find(slot), last = S.emission_owner.end();
        const auto was = S.emission_last.find(slot);
        const auto job = S.emission_job_last.find(slot);
        if (owner == last || owner->second != gh || was == S.emission_last.end() || job == S.emission_job_last.end()) return;
        if (!(was->second.scale[0] + was->second.scale[1] + was->second.scale[2] > 0.0f)) return;   // (already zero)
        // (a geometry is drawn more than once a frame, a lantern out beside one that is lit from one buffer: the glow is off only when no draw of it said on for 120 frames, as a much weaker draw is not believed either.
        // Zeroing at the first off draw left the family's records at zero: the lanterns did not glow)
        const auto on = S.emission_on.find(slot);
        if (on != S.emission_on.end() && texture_frame_no() - on->second < 120) return;
        EmissionJob zero = job->second;
        zero.scale[0] = zero.scale[1] = zero.scale[2] = zero.scale[3] = 0.0f;
        S.emission_jobs.push_back(zero);
        was->second = {{0.0f, 0.0f, 0.0f}, 0};   // (frame 0: a draw that says on again is not held back by the 8 frames)
    };
    if (!(kf >= 0 && kf < 7 && jf >= 0 && jf < 64 && intensity > 0 && power > 0)) return glow_off();
    const uint32_t k = (uint32_t)kf, j = (uint32_t)jf;
    const float c[3] = {w(4 * j + 32), w(4 * j + 33), w(4 * j + 34)};
    if (!(c[0] > 0 || c[1] > 0 || c[2] > 0)) return glow_off();
    // (a block whose glow words are all their defaults, intensity, power, radius and the colour exactly 1, is no light: Link
    // and the Know-It-All house's trunk carry one and glowed grey. RX_VK_RT_EMISSION_DEFAULTS=1 takes them as before)
    static const bool defaults = env_int("RX_VK_RT_EMISSION_DEFAULTS", 0) != 0;
    // (ours, not #727's: a default block is one whatever its radius word: Link's carried a radius that was not exactly 1 and passed #727's equality; a radius of 0.01 or less is no glow)
    // (ours, not #727's, from the day run's window frames: a block whose chosen colour is EXACTLY white (1 1 1) has no glow colour at all, whatever its intensity, power, radius and mask: the colour table's neutral
    // entry, as a painted frame's or a wall's block has it (slot 236: intensity 0.8, power 1, radius 0.4, colour 1 1 1, mask 1: a record of 1.3 grey over the white frames of a window by day). A lantern's glow has a hue)
    if (!defaults && c[0] == 1 && c[1] == 1 && c[2] == 1) return glow_off();
    if (!(radius_raw > 0.01f)) return glow_off();
    // (the falloff over the surface, from the geometry; the wrapped N.L taken as a half)
    const float point[3] = {w(56), w(57), w(58)};
    const float falloff = glow_falloff(S, g, radius, point);
    if (falloff <= 0) return glow_off();
    float scale[3];
    for (int i = 0; i < 3; i++) scale[i] = std::min(intensity * power / (radius * radius) * falloff * 0.5f * gain * std::max(c[i], 0.0f), 1000.0f);
    // (the mask: the material's texture k)
    const Shader::TextureDescriptor* mask = nullptr;
    for (const auto& td : fs.info.texture_descriptors)
        if (td.cbuf_index == 2 && td.cbuf_offset == (k < 6 ? 0x20 + 8 * k : 0x68) && td.type == Shader::TextureType::Color2D) mask = &td;
    if (!mask) return;
    const uint64_t frame = texture_frame_no();
    // (a slot is an albedo texture's: two geometries with that albedo may glow apart, a lantern's frame not. The first
    // glowing geometry owns the slot's emission; another gets a slot of its own, the same albedo)
    if (const auto owner = S.emission_owner.find(slot); owner != S.emission_owner.end() && owner->second != gh) {
        const auto known = S.slot_mean.find(slot);
        if (S.materials_next >= kMaterials || known == S.slot_mean.end()) return;
        MeanJob t = known->second;
        const uint32_t own = S.materials_next++;
        t.slot = own;
        S.mean_jobs.push_back(t);
        S.slot_mean[own] = t;
        material.slot = slot = own;
    }
    // (ours, not #727's: the slot's owner is set once a record is written, below: a geometry that returns before it (no mask texture, a screen buffer) owns nothing, and the emitters do not say it has a record)
    if (const auto owner = S.emission_owner.find(slot); owner != S.emission_owner.end() && owner->second == gh) S.emission_on[slot] = frame, S.emission_program[slot] = program;
    const auto last = S.emission_last.find(slot);
    if (last != S.emission_last.end()) {
        float change = 0, size = 1e-6f, now = 0;
        for (int i = 0; i < 3; i++) change += std::fabs(scale[i] - last->second.scale[i]), size += last->second.scale[i], now += scale[i];
        if (change < 0.1f * size || frame - last->second.frame < 8) return;
        // (the same geometry drawn with a much weaker glow too, two lanterns from one buffer: the stronger stands a while)
        if (now < 0.5f * size && frame - last->second.frame < 120) return;
    }
    const uint32_t handle = stage_cbuf_word(s, fs, mask->cbuf_index, mask->cbuf_offset);
    EmissionJob job{};
    if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &job.tex, &job.view, &job.has_view)) return;
    if (const Texture* t = texture_get(&job.tex, true); !t || t->levels < 2) return;   // (a screen buffer: no glow)
    job.slot = slot;
    std::memcpy(job.scale, scale, sizeof scale);
    S.emission_jobs.push_back(job);
    S.emission_owner[slot] = gh, S.emission_on[slot] = frame, S.emission_program[slot] = program;   // (ours, not #727's: the owner, now that a record is written)
    S.emission_job_last[slot] = job;   // (ours, not #727's)
    S.emission_last[slot] = {{scale[0], scale[1], scale[2]}, frame};
    static std::atomic<int> told{0};
    if (told++ < 40)
        logf("vk: rt scene: material slot %u glows: colour %.4g %.4g %.4g (c5: intensity %g, power %g, radius %g, colour %u, mask texture %u; "
             "falloff %.4g, point %g %g %g)", slot, scale[0], scale[1], scale[2], intensity, power, radius, j, k, falloff, point[0], point[1], point[2]);
}

/// (ours, not #727's) A window program's draw: its geometry gets a slot of its own (a slot is an albedo texture's: a wall that shares the window's texture would be measured as glow too, so the window never
/// shares) and the slot's emission record says alpha 3 with the class's upper bound while the emitters say the pane is lit now (the rule that makes it a light, by the time of day too), else 0.
/// A program the emitters withhold (panes that are not planes, a folded colour above the bound: 7b79f) and one the glow family has a record for are left alone
void window_emission(State& S, const Program& p, Material& material, uint64_t gh) {
    const emitters::WindowState w = emitters::window_state(p.key);
    if (!w.known || !material.slot || material.slot >= kMaterials) return;
    if (const auto owner = S.emission_owner.find(material.slot); owner != S.emission_owner.end() && owner->second == gh) return;   // (the glow family's record stands)
    const uint64_t frame = texture_frame_no();
    auto it = S.window_slots.find(gh);
    if (it == S.window_slots.end()) {
        if (!w.on || w.withheld) return;   // (nothing to flag yet: the geometry keeps its slot, shared or not)
        const auto known = S.slot_mean.find(material.slot);
        if (S.materials_next >= kMaterials || known == S.slot_mean.end()) return;   // (no room, or its mean is not asked yet: next frame)
        MeanJob t = known->second;
        const uint32_t own = S.materials_next++;
        t.slot = own;
        S.mean_jobs.push_back(t);
        S.slot_mean[own] = t;
        material.slot = own;
        // (the geometry's stored instance rows keep the custom index they were written with: MaterialWatch (material_note's exit) marks the geometry's rows for a rewrite, and this rewrites every stored
        // row at the next frame besides, so that a pane placed before the swap does not keep the old shared slot, which has no record)
        glass::rules_changed();
        State::WindowSlot ws;
        ws.slot = own, ws.program = p.key;
        it = S.window_slots.emplace(gh, ws).first;
    }
    State::WindowSlot& ws = it->second;
    const bool on = w.on && !w.withheld;
    bool same = ws.on == on && frame - ws.frame < 600;
    for (int i = 0; i < 3; i++) same = same && std::fabs(ws.bound[i] - (on ? w.value[i] : 0.0f)) <= 0.1f * std::max(ws.bound[i], 1e-3f);
    if (same) return;
    ws.on = on, ws.frame = frame;
    for (int i = 0; i < 3; i++) ws.bound[i] = on ? w.value[i] : 0.0f;
    S.emission_direct.push_back({ws.slot, {ws.bound[0], ws.bound[1], ws.bound[2], on ? 3.0f : 0.0f}});
}

/// (ours, not #727's) The flip-book flame family's sprites (emitters::draw made them lights this draw: emitters::sprite_jobs): the flame's texture array (the fragment stage's texture at constant block 2, offset 0x48:
/// the family's own layout, hash rt_emitters::kFlipbookHash) is read by one job a sprite (shaders/rt_flame_emit.comp), which writes the sprite's emission record this frame. The first call reserves the
/// slots of the records (rt_flame_sprite::kSlots) and tells the emitters; a draw whose texture cannot be found queues nothing: its sprites' records are not written, and a lane never written is 0, dark
void flame_sprite_note(State& S, const NvnState& s, const Program& p) {
    if (emitters::sprite_pool_wanted()) {
        if (S.materials_next + rt_flame_sprite::kSlots <= kMaterials) {
            emitters::set_sprite_pool(S.materials_next, rt_flame_sprite::kSlots);
            S.materials_next += rt_flame_sprite::kSlots;
        }
        return;
    }
    std::vector<emitters::SpriteJob> jobs;
    if (!emitters::sprite_jobs(p.key, jobs)) return;
    const Stage* fs = nullptr;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 1) fs = &st;
    if (!fs) return;
    const Shader::TextureDescriptor* tex = nullptr;
    for (const auto& td : fs->info.texture_descriptors)
        if (td.type == Shader::TextureType::ColorArray2D && td.cbuf_index == 2 && (td.cbuf_offset == 0x48 || !tex)) tex = &td;   // (the family's own place, 0x48; a program named by flameprog= has its first array texture)
    if (!tex) return;
    nvn_tex nt{};
    nvn_view nv{};
    bool has_view = false;
    const uint32_t handle = stage_cbuf_word(s, *fs, tex->cbuf_index, tex->cbuf_offset);
    if (!(handle & 0xFFFFF) || !texture_of(static_cast<int>(handle & 0xFFFFF), &nt, &nv, &has_view)) return;
    const Texture* t = texture_get(&nt, true);
    if (!t || t->layers < 1) return;
    for (const emitters::SpriteJob& j : jobs) {
        if (S.sprite_jobs.size() >= 64) break;
        State::SpriteGpuJob g;
        g.slot = j.slot, g.tex = nt, g.view = nv, g.has_view = has_view;
        std::memcpy(&g.push[0], &g.slot, 4);
        g.push[1] = j.layer, g.push[2] = j.opacity, g.push[3] = j.gain;
        std::memcpy(&g.push[4], j.in4, 16), std::memcpy(&g.push[8], j.in5, 16), std::memcpy(&g.push[12], j.in12, 16), std::memcpy(&g.push[16], j.uv, 16);
        S.sprite_jobs.push_back(g);
    }
    if (S.sprite_jobs_told++ == 0)
        logf("vk: rt scene: flip-book flame sprites: program %016llx, texture handle %u (%u layers, %ux%u), %zu sprites this frame: each is a job of rt_flame_emit.comp into its own slot", static_cast<unsigned long long>(p.key),
             handle & 0xFFFFF, t->layers, t->width, t->height, jobs.size());
}

/// (ours, not #727's) The status lines of the emission records: the glow family's slots whose record is not zero now, by program (they must be what #727 wrote while the glow is on), and the windows' slots
/// flagged alpha 3 now by program, with the draws withheld and why (the numbers of the first of each program)
void window_report(const State& S) {
    const auto by_program = [](const std::vector<uint64_t>& programs) {
        std::vector<std::pair<uint64_t, uint32_t>> counts;
        for (const uint64_t k : programs) {
            const auto at = std::find_if(counts.begin(), counts.end(), [&](const std::pair<uint64_t, uint32_t>& x) { return x.first == k; });
            if (at == counts.end()) counts.push_back({k, 1});
            else at->second++;
        }
        std::string list;
        for (const auto& x : counts) {
            char b[40];
            std::snprintf(b, sizeof b, " %016llx x%u", static_cast<unsigned long long>(x.first), x.second);
            list += b;
        }
        return list.empty() ? std::string(" none") : list;
    };
    std::vector<uint64_t> family, windows;
    uint32_t dead = 0;
    for (const auto& kv : S.emission_last) {
        const bool lit = kv.second.scale[0] + kv.second.scale[1] + kv.second.scale[2] > 0.0f;
        if (!lit) dead++;
        else if (const auto prog = S.emission_program.find(kv.first); prog != S.emission_program.end()) family.push_back(prog->second);
    }
    for (const auto& kv : S.window_slots)
        if (kv.second.on) windows.push_back(kv.second.program);
    logf("vk: rt scene: the glow family's emission records: %zu slots with a record that is not zero now, %u zeroed (off for 120 frames); by program:%s", family.size(), dead, by_program(family).c_str());
    logf("vk: rt scene: the windows' emission records: %zu slots flagged alpha 3 now (glow on), %zu windows' geometries have a slot of their own; by program:%s; withheld: %s", windows.size(),
         S.window_slots.size(), by_program(windows).c_str(), emitters::withheld_summary().empty() ? "none" : emitters::withheld_summary().c_str());
}

/// A lit draw of the scene (the forward lighting's: it tests the depth and leaves it): its geometry's material, once. The
/// albedo is taken to be the fragment stage's first 2D texture sampled through an sRGB view (the normal maps, masks and
/// lookup tables are linear); its mean is asked of the GPU (shaders/rt_scene_mean.comp) into the materials' buffer, a slot a
/// texture, and the geometry's instances carry that slot as their custom index. Not found: asked again 600 frames on
/// The colour a lit draw multiplies its albedo by: its material block's first colour (c5 words 32-34), for the programs
/// whose fragment stage takes its albedo as saturate(texture x c5[32..34]) (the Eden IR, RX_VK_IR). A rupee's gem texture
/// is pale, its green or blue that colour (program a5ab9e9efb5f0553, the Kokiri stream: c5[32..34] 0.014 0.05 1 on the
/// blue one), and its record, the texture's mean alone, was grey-white in a reflection. Not every program's block means
/// that there: in ab82811383b384b5 the same words are added (fma(x, a, c5[32])), some read them as integers, and many
/// hold 0 0 0 or pure 1 0 0 there, so a tint taken from every draw would recolour them (11-16: 1 0 0, 1 0 1, 0 0 0 seen).
/// RX_VK_RT_TINT_PROGS=<key>,...: the programs (default the rupees'); RX_VK_RT_TINT=0: none. Each part a fraction (0 to 1);
/// false: no tint
bool material_tint(const NvnState& s, const Stage& fs, uint64_t program, float tint[3]) {
    static const bool on = env_int("RX_VK_RT_TINT", 1) != 0;
    static const std::vector<uint64_t> progs = [] {
        std::vector<uint64_t> v;
        const char* e = getenv("RX_VK_RT_TINT_PROGS");
        for (const char* q = e ? e : "a5ab9e9efb5f0553"; *q;) {
            char* end;
            const uint64_t k = strtoull(q, &end, 16);
            if (end == q) break;
            v.push_back(k);
            q = *end == ',' ? end + 1 : end;
        }
        return v;
    }();
    if (!on || std::find(progs.begin(), progs.end(), program) == progs.end() || fs.info.constant_buffer_used_sizes[5] < 35 * 4)
        return false;
    bool any = false;
    for (int i = 0; i < 3; i++) {
        const uint32_t u = stage_cbuf_word(s, fs, 5, (32 + i) * 4);
        float f;
        std::memcpy(&f, &u, 4);
        if (!std::isfinite(f) || f < 0 || f > 1) return false;
        tint[i] = f;
        any |= f < 0.98f;
    }
    return any;
}

/// A tinted program's own light, its emission record (the materials' second block, shaders/rt_scene_emission.comp with
/// scale.w 2): the rupees' program (a5ab9e9efb5f0553, its Eden IR) adds c5[106] x (30 x S + M x G x c5[32..34]) to its lit
/// sum, S a sphere map's colour (sampled where the view-space normal points, turned by c5[79]), M x G a glow mask's red channel
/// times a falloff about a point (the lanterns' kind, small on a rupee). The record is c5[106] x 30 x the sphere map's mean,
/// so a reflection's ray that hits a rupee off the screen finds it about as bright as the screen shows it, not its albedo lit
/// flat (dark green). The sphere map is the program's second sRGB colour texture in the material block's textures (c2: the
/// first is the albedo; the normal, height and mask maps are linear), or RX_VK_RT_TINT_SHEEN=<c2 offset, hex>; 0: none
void tinted_sheen(State& S, const NvnState& s, const Stage& fs, const Program& p, uint32_t slot, uint32_t albedo_cbuf, uint32_t albedo_offset) {
    static const char* const want = getenv("RX_VK_RT_TINT_SHEEN");
    static const long offset = want ? strtol(want, nullptr, 16) : -1;
    if (offset == 0 || fs.info.constant_buffer_used_sizes[5] < 107 * 4) return;
    uint32_t c5w = stage_cbuf_word(s, fs, 5, 106 * 4);
    float intensity;
    std::memcpy(&intensity, &c5w, 4);
    if (!std::isfinite(intensity) || intensity <= 0 || intensity > 10) return;
    for (const auto& td : fs.info.texture_descriptors) {
        if (td.type != Shader::TextureType::Color2D || td.cbuf_index != 2 || (td.cbuf_index == albedo_cbuf && td.cbuf_offset == albedo_offset))
            continue;
        if (offset > 0 ? td.cbuf_offset != (uint32_t)offset : td.cbuf_offset < 0x20 || td.cbuf_offset > 0x68) continue;
        const uint32_t handle = stage_cbuf_word(s, fs, td.cbuf_index, td.cbuf_offset);
        EmissionJob job{};
        if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &job.tex, &job.view, &job.has_view)) continue;
        Texture* t = texture_get(&job.tex, true);
        if (!t || t->type != VK_IMAGE_TYPE_2D) continue;
        VkFormat vf = VK_FORMAT_UNDEFINED;
        if (!texture_view(t, &job.tex, job.has_view ? &job.view : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, &vf) || (offset < 0 && !is_srgb(vf)))
            continue;
        job.slot = slot;
        for (int i = 0; i < 3; i++) job.scale[i] = 30.0f * intensity;
        job.scale[3] = 2.0f;   // (its colour's mean, and the record marked as the program's own light)
        S.emission_jobs.push_back(job);
        static std::atomic<int> told{0};
        if (told++ < 16)
            logf("vk: rt scene: material slot %u's own light: c5[106] %g x 30 x texture #%u's mean (c2+%#x, %ux%u, program %016llx)", slot,
                 intensity, t->id, td.cbuf_offset, t->width, t->height, (unsigned long long)p.key);
        return;
    }
}

/// A tinted lit draw's record: its albedo's mean times the tint, a slot a texture and tint, kept for its geometry and object
/// block (scene_tlas places the instance with it ahead of the geometry's own)
void tinted_material(State& S, const NvnState& s, const Stage& fs, const Program& p, uint64_t gh, const float tint[3]) {
    const uint64_t okey = mix(gh, s.ubo[0][1].addr);
    if (S.object_material.count(okey)) return;
    int tries = 0;
    for (const auto& td : fs.info.texture_descriptors) {
        if (td.type != Shader::TextureType::Color2D || tries++ >= 8) continue;
        const uint32_t handle = stage_cbuf_word(s, fs, td.cbuf_index, td.cbuf_offset);
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view)) continue;
        Texture* t = texture_get(&nt, true);
        if (!t || t->type != VK_IMAGE_TYPE_2D) continue;
        VkFormat vf = VK_FORMAT_UNDEFINED;
        const VkImageView view = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, &vf);
        if (!view || !is_srgb(vf)) continue;
        uint64_t tkey = t->id;
        for (int i = 0; i < 3; i++) tkey = mix(tkey, (uint64_t)std::lround(tint[i] * 1000.0f));
        if (const auto known = S.tint_slot.find(tkey); known != S.tint_slot.end()) {
            S.object_material[okey] = known->second;
            return;
        }
        if (S.materials_next >= kMaterials || S.object_material.size() >= 65536) return;
        const uint32_t slot = S.materials_next++;
        S.tint_slot[tkey] = slot, S.object_material[okey] = slot;
        MeanJob job{slot, nt, nv, has_view};
        std::memcpy(job.tint, tint, sizeof job.tint);
        S.mean_jobs.push_back(job);
        S.slot_mean[slot] = S.mean_jobs.back();
        static std::atomic<int> told{0};
        if (told++ < 16)
            logf("vk: rt scene: material slot %u: texture #%u's mean times the draw's colour %.3g %.3g %.3g (program %016llx)", slot, t->id,
                 tint[0], tint[1], tint[2], (unsigned long long)p.key);
        tinted_sheen(S, s, fs, p, slot, td.cbuf_index, td.cbuf_offset);
        return;
    }
}

void material_note(State& S, const NvnState& s, const Program& p, const Geo& g, bool ground = false) {
    const uint64_t gh = GeoHash{}(g), frame = texture_frame_no();
    if (hrec::wanted()) hrec::lit_draw(gh, s, p);
    Material& m = S.geo_material[gh];
    // (ours, not #727's: a material assigned or changed for this geometry, or a tinted one for an object of it: the instance store writes its slots again)
    const struct MaterialWatch {
        State& S;
        const Material& m;
        uint64_t gh;
        uint32_t slot;
        size_t objects;
        ~MaterialWatch() {
            if (m.slot != slot || S.object_material.size() != objects) inst::store().material_changed(gh);
        }
    } material_watch{S, m, gh, m.slot, S.object_material.size()};
    const Stage* fs = nullptr;
    for (const Stage& st : p.stages)
        if (st.nvn_stage == 1) fs = &st;
    if (S.log_frame && fs && (S.lit_logged < 60 || ground)) {   // (RX_VK_RT_SCENE_LOG: what a lit draw's fragment stage samples)
        S.lit_logged++;
        char line[1900];
        int n = snprintf(line, sizeof line, "vk: rt scene log: lit%s prog %016llx slot %u:", ground ? " ground" : "", (unsigned long long)p.key, m.slot);
        for (const auto& td : fs->info.texture_descriptors) {
            if (n > 1700) break;
            const uint32_t handle = stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset);
            nvn_tex nt;
            nvn_view nv;
            bool has_view = false;
            VkFormat vf = VK_FORMAT_UNDEFINED;
            Texture* t = (handle & 0xFFFFF) && texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view) ? texture_get(&nt, true) : nullptr;
            if (t) texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, &vf);
            n += snprintf(line + n, sizeof line - n, " [c%u+%#x type %d: #%u nvn %d image %d view %d %ux%u/%u]", td.cbuf_index, td.cbuf_offset,
                          (int)td.type, t ? t->id : 0, t ? t->nvn_format : 0, t ? (int)t->format : 0, (int)vf, t ? t->width : 0,
                          t ? t->height : 0, t ? t->levels : 0);
        }
        logf("%s", line);
    }
    // (RX_VK_RT_MAT_LOG=<lines>, a test: each small lit geometry once, its program, textures, vertex attributes and the
    // material block c5's first 64 words: where a colour the albedo's mean lacks comes from)
    static const int mat_log = env_int("RX_VK_RT_MAT_LOG", 0);
    if (mat_log > 0 && fs && g.count < 4000 && !ground && !fs->info.texture_descriptors.empty()) {
        static std::unordered_set<uint64_t> seen;
        static int told = 0;
        if (told < mat_log && seen.insert(gh).second) {
            told++;
            char line[6000];
            int n = snprintf(line, sizeof line, "vk: rt scene mat: prog %016llx geo %016llx %d indices slot %u attrs", (unsigned long long)p.key,
                                         (unsigned long long)gh, g.count, m.slot);
            for (int i = 0; i < s.nvattr && i < 12; i++) {
                const nvn_va_st a = attr(s, i);
                if (n < 5600) n += snprintf(line + n, sizeof line - n, " %d:%x+%u/s%u", i, (unsigned)a.fmt, (unsigned)a.offset, (unsigned)a.stream);
            }
            if (n < 5600) n += snprintf(line + n, sizeof line - n, " | tex");
            for (const auto& td : fs->info.texture_descriptors) {
                const uint32_t handle = stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset);
                nvn_tex nt;
                nvn_view nv;
                bool has_view = false;
                Texture* t = (handle & 0xFFFFF) && texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view) ? texture_get(&nt, true) : nullptr;
                VkFormat vf = VK_FORMAT_UNDEFINED;
                if (t) texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, &vf);
                if (n < 5600) n += snprintf(line + n, sizeof line - n, " c%u+%#x:%d#%u%s%ux%u", td.cbuf_index, td.cbuf_offset, (int)td.type, t ? t->id : 0,
                                  vf != VK_FORMAT_UNDEFINED && is_srgb(vf) ? "s" : "", t ? t->width : 0, t ? t->height : 0);
            }
            if (n < 5600) n += snprintf(line + n, sizeof line - n, " | c5 %u:", fs->info.constant_buffer_used_sizes[5]);
            for (uint32_t i = 0; i < 112 && i * 4 < fs->info.constant_buffer_used_sizes[5]; i++) {
                const uint32_t u = stage_cbuf_word(s, *fs, 5, i * 4);
                float f;
                std::memcpy(&f, &u, 4);
                if (n < 5600 && !(i % 4)) n += snprintf(line + n, sizeof line - n, " [%u]", i);
                if (n < 5600) n += snprintf(line + n, sizeof line - n, " %.3g", std::isfinite(f) ? f : 0.0f);
            }
            if (s.ubo[0][1].addr) {   // (the object block's first 12 words: its matrix, where it stands)
                float o[12] = {};
                ub_read(s.ubo[0][1].addr, o, std::min<uint64_t>(s.ubo[0][1].size, sizeof o));
                if (n < 5600) n += snprintf(line + n, sizeof line - n, " | c4 %.2f %.2f %.2f", o[3], o[7], o[11]);
            }
            logf("%s", line);
        }
    }
    if (ground && fs) return ground_material(S, s, *fs);   // (the patches share their grid: a material a map)
    S.st_mat[0]++;
    // (a tinted draw: its slot by its geometry and object block, the geometry's own record left as it is)
    if (float t[3]; fs && s.ubo[0][1].addr && material_tint(s, *fs, p.key, t)) return tinted_material(S, s, *fs, p, gh, t);
    if (m.slot && fs) emission_note(S, s, *fs, m, gh, g, p.key);
    if (m.slot && fs) window_emission(S, p, m, gh);   // (ours, not #727's: a window program's slot, alpha 3 while its glow is on)
    // (ours, not #727's: the lights this draw made stand on this material slot: the path mode's emissive list reads the slot's record, where it has one: the glow family's, or the window's own)
    if (m.slot) emitters::note_draw_slot(m.slot, S.window_slots.count(gh) != 0 || (S.emission_owner.count(m.slot) != 0 && S.emission_owner[m.slot] == gh), S.window_slots.count(gh) != 0);
    if (m.slot) return void(S.st_mat[1]++);
    if (!fs || fs->info.texture_descriptors.empty()) return void(S.st_mat[2]++);   // (no textures: a depth-only draw of it)
    int mine = m.prog[0] == p.key ? 0 : m.prog[1] == p.key ? 1 : -1;
    if (mine >= 0 && frame < m.retry[mine]) return void(S.st_mat[3]++);
    S.st_mat[4]++;
    if (mine < 0) mine = m.prog[0] ? 1 : 0;
    m.prog[mine] = p.key, m.retry[mine] = frame + 600;
    int tries = 0;
    for (const auto& td : fs->info.texture_descriptors) {
        if (td.type != Shader::TextureType::Color2D || tries++ >= 8) continue;
        const uint32_t handle = stage_cbuf_word(s, *fs, td.cbuf_index, td.cbuf_offset);
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (!(handle & 0xFFFFF) || !texture_of((int)(handle & 0xFFFFF), &nt, &nv, &has_view)) continue;
        Texture* t = texture_get(&nt, true);
        if (!t || t->type != VK_IMAGE_TYPE_2D) continue;
        VkFormat vf = VK_FORMAT_UNDEFINED;
        const VkImageView view = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample, &vf);
        if (!view || !is_srgb(vf)) continue;
        const auto known = S.tex_slot.find(t->id);
        if (known != S.tex_slot.end()) {
            m.slot = known->second;
            return;
        }
        if (S.materials_next >= kMaterials) return;   // (full: grey from here on)
        m.slot = S.materials_next++;
        S.tex_slot[t->id] = m.slot;
        S.mean_jobs.push_back({m.slot, nt, nv, has_view});
        S.slot_mean[m.slot] = S.mean_jobs.back();
        S.st_mat[5]++;
        return;
    }
}

bool make_mean(State& S) {
    if (S.mean_tried) return S.mean != VK_NULL_HANDLE;
    S.mean_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return false;
    const VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 2, li.pBindings = b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};   // (the slot, and rt_scene_mean.comp's tint at 16)
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.mean_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_MEAN_COMP_SPV, mi.pCode = RT_SCENE_MEAN_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.mean_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.mean) != VK_SUCCESS) S.mean = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    mi.codeSize = sizeof RT_SCENE_MEAN_ARRAY_COMP_SPV, mi.pCode = RT_SCENE_MEAN_ARRAY_COMP_SPV;
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) == VK_SUCCESS) {   // (without it the cards' records stay grey)
        ci.stage.module = m;
        if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.mean_array) != VK_SUCCESS) S.mean_array = VK_NULL_HANDLE;
        vkDestroyShaderModule(dev.device, m, nullptr);
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, si.maxLod = VK_LOD_CLAMP_NONE;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev.device, &si, nullptr, &S.mips) != VK_SUCCESS) S.mips = VK_NULL_HANDLE, S.mean = VK_NULL_HANDLE;
    return S.mean != VK_NULL_HANDLE;
}

/// shaders/rt_scene_emission.comp's pipeline: the mask, the materials (both blocks); the slot and the colour
bool make_emission(State& S) {
    if (S.emission_tried) return S.emission != VK_NULL_HANDLE;
    S.emission_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR || !S.mips) return false;
    const VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 2, li.pBindings = b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.emission_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_EMISSION_COMP_SPV, mi.pCode = RT_SCENE_EMISSION_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.emission_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.emission) != VK_SUCCESS) S.emission = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    logf("vk: rt scene: the materials' emissions %s", S.emission ? "ready" : "not made");
    return S.emission != VK_NULL_HANDLE;
}

/// (ours, not #727's) shaders/rt_flame_emit.comp's pipeline: the flame's texture array, the materials; 80 bytes of push constants: the slot, the layer, the opacity, the gain, the colour pair, the weights, the coordinates
bool make_flame_emit(State& S) {
    if (S.flame_emit_tried) return S.flame_emit != VK_NULL_HANDLE;
    S.flame_emit_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR || !S.mips) return false;
    const VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 2, li.pBindings = b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 80};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.flame_emit_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_FLAME_EMIT_COMP_SPV, mi.pCode = RT_FLAME_EMIT_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.flame_emit_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.flame_emit) != VK_SUCCESS) S.flame_emit = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    logf("vk: rt scene: the flip-book flame sprites' emission job %s", S.flame_emit ? "ready" : "not made: the flames stay dark");
    return S.flame_emit != VK_NULL_HANDLE;
}

/// shaders/rt_scene_mean_ground.comp's pipeline: the albedo array, the materials, the map; the slot and the layers' table
bool make_ground(State& S) {
    if (S.ground_tried) return S.ground != VK_NULL_HANDLE;
    S.ground_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR || !S.mips) return false;
    const VkDescriptorSetLayoutBinding b[3] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 3, li.pBindings = b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.ground_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_MEAN_GROUND_COMP_SPV, mi.pCode = RT_SCENE_MEAN_GROUND_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.ground_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.ground) != VK_SUCCESS) S.ground = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    logf("vk: rt scene: the ground's materials' pipeline %s", S.ground ? "ready" : "not made: the ground stays grey");
    return S.ground != VK_NULL_HANDLE;
}

/// The materials' buffer, every record grey until its texture's mean is in (made at the first top level, in cmd). Two blocks
/// of kMaterials records: the albedos' means, then the emissions (zero: none), rt::scene_materials
bool make_materials(State& S, VkCommandBuffer cmd) {
    if (S.materials) return true;
    if (!create_device_buffer((uint64_t)kMaterials * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, S.materials,
                              S.materials_memory))
        return S.materials = VK_NULL_HANDLE, false;
    std::vector<float> grey((size_t)kMaterials * 4);
    for (size_t i = 0; i < grey.size(); i++) grey[i] = (i & 3) == 3 ? 1.0f : 0.5f;
    vkCmdUpdateBuffer(cmd, S.materials, 0, (uint64_t)kMaterials * 16, grey.data());   // (65536 bytes: one update's most)
    vkCmdFillBuffer(cmd, S.materials, (uint64_t)kMaterials * 16, (uint64_t)kMaterials * 16, 0);   // (the emissions: none known)
    return true;
}

// ---- the mesh draws ------------------------------------------------------------------------------------------------------
constexpr uint32_t kMeshSlots = 1024, kMeshSlotWords = 128;   // (a draw's count, then its first triangle's records)
/// (ours, not #727's) A mesh slot: from the pool, which takes back those of the entries given up (cloth_keep::SlotPool); 0 none
uint32_t take_mesh_slot(State& S) {
    S.mesh_pool.capacity = kMeshSlots;
    return S.mesh_pool.take();
}
bool make_mesh(State& S) {
    if (S.mesh_tried) return S.mesh != VK_NULL_HANDLE;
    S.mesh_tried = true;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(MeshPush)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.mesh_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_MESH_COMP_SPV, mi.pCode = RT_SCENE_MESH_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.mesh_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.mesh) != VK_SUCCESS) S.mesh = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    static const uint64_t want = (uint64_t)std::clamp(env_int("RX_VK_RT_MESH_MB", 96), 8, 2048) << 20;
    void* map = nullptr;
    if (S.mesh &&
        create_device_buffer(want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                             S.mesh_arena, S.mesh_arena_memory, true) &&
        create_buffer(kMeshSlots * kMeshSlotWords * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true, S.mesh_counts,
                      S.mesh_counts_memory, &map) &&
        map) {
        S.mesh_arena_address = address_of(S.mesh_arena), S.mesh_arena_bytes = want;
        S.mesh_counts_map = (uint32_t*)map, S.mesh_counts_address = address_of(S.mesh_counts);
        std::memset(map, 0, kMeshSlots * kMeshSlotWords * 4);
        flush_mapped(S.mesh_counts_memory, kMeshSlots * kMeshSlotWords * 4);
    } else {
        S.mesh = VK_NULL_HANDLE;
    }
    logf("vk: rt scene: the mesh draws' pipeline and their %llu MB of triangles %s (the compute fallback's records are read)",
         (unsigned long long)(want >> 20), S.mesh ? "ready" : "not made: grass and foliage are left out");
    return S.mesh != VK_NULL_HANDLE;
}

bool make_omm(State& S) {
    if (S.omm_tried) return S.omm != VK_NULL_HANDLE;
    S.omm_tried = true;
    if (!omm_ok || !dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return false;
    const VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = 1, li.pBindings = &b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(OmmPush)};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.omm_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_OMM_COMP_SPV, mi.pCode = RT_SCENE_OMM_COMP_SPV;
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.omm_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.omm) != VK_SUCCESS) S.omm = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    if (!S.mips) {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, si.maxLod = VK_LOD_CLAMP_NONE;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(dev.device, &si, nullptr, &S.mips) != VK_SUCCESS) S.mips = VK_NULL_HANDLE;
    }
    mi.codeSize = sizeof RT_SCENE_OMM_SHAPE_COMP_SPV, mi.pCode = RT_SCENE_OMM_SHAPE_COMP_SPV;
    if (VkShaderModule sm{}; vkCreateShaderModule(dev.device, &mi, nullptr, &sm) == VK_SUCCESS) {   // (without it those leaves are whole)
        ci.stage.module = sm;
        if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.omm_shape) != VK_SUCCESS) S.omm_shape = VK_NULL_HANDLE;
        vkDestroyShaderModule(dev.device, sm, nullptr);
    }
    {   // (the models with vertex buffers: the same set layout, their own push constants; a model's coordinates may tile)
        const VkPushConstantRange cr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CutPush)};
        pi.pPushConstantRanges = &cr;
        mi.codeSize = sizeof RT_SCENE_CUT_COMP_SPV, mi.pCode = RT_SCENE_CUT_COMP_SPV;
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR, si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, si.maxLod = VK_LOD_CLAMP_NONE;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        VkShaderModule cm{};
        if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.cut_layout) == VK_SUCCESS &&
            vkCreateSampler(dev.device, &si, nullptr, &S.repeat) == VK_SUCCESS &&
            vkCreateShaderModule(dev.device, &mi, nullptr, &cm) == VK_SUCCESS) {
            ci.stage.module = cm, ci.layout = S.cut_layout;
            if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.cut) != VK_SUCCESS) S.cut = VK_NULL_HANDLE;
            vkDestroyShaderModule(dev.device, cm, nullptr);
            mi.codeSize = sizeof RT_SCENE_CUT_HOLES_COMP_SPV, mi.pCode = RT_SCENE_CUT_HOLES_COMP_SPV;
            if (vkCreateShaderModule(dev.device, &mi, nullptr, &cm) == VK_SUCCESS) {
                ci.stage.module = cm;
                if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.holes) != VK_SUCCESS) S.holes = VK_NULL_HANDLE;
                vkDestroyShaderModule(dev.device, cm, nullptr);
            }
        }
        if (!S.point) {
            VkSamplerCreateInfo ni{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            ni.magFilter = ni.minFilter = VK_FILTER_NEAREST, ni.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            ni.addressModeU = ni.addressModeV = ni.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            if (vkCreateSampler(dev.device, &ni, nullptr, &S.point) != VK_SUCCESS) S.point = VK_NULL_HANDLE;
        }
    }
    constexpr uint64_t kArena = 32 << 20, kScratch = 64 << 20;
    if (S.omm && S.mips &&
        create_device_buffer(kArena, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                         VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT,
                             S.omm_arena, S.omm_arena_memory, true) &&
        create_device_buffer(kScratch, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, S.omm_scratch,
                             S.omm_scratch_memory, true)) {
        S.omm_arena_address = address_of(S.omm_arena), S.omm_arena_bytes = kArena;
        S.omm_scratch_address = address_of(S.omm_scratch), S.omm_scratch_bytes = kScratch;
    } else {
        S.omm = VK_NULL_HANDLE, S.cut = VK_NULL_HANDLE;
    }
    logf("vk: rt scene: the cards' opacity micromaps %s", S.omm ? "ready" : "not made: the cards are whole triangles");
    return S.omm != VK_NULL_HANDLE;
}
void drop_micromap(State& S, MeshEntry& e) {
    if (!e.mm) return;
    const VkMicromapEXT mm = e.mm;
    const VkBuffer buffer = e.mm_buffer;
    const VmaAllocation memory = e.mm_memory;
    later(S, [mm, buffer, memory] {
        mm_destroy(dev.device, mm, nullptr);
        destroy_buffer(buffer, memory);
    });
    e.mm = VK_NULL_HANDLE, e.mm_buffer = VK_NULL_HANDLE, e.mm_memory = nullptr;
}

/// The cards' micro-triangles a triangle, as a subdivision level: 3 (64), RX_VK_RT_OMM_LEVEL up to 5 (1024)
uint32_t mesh_omm_level() {
    static const uint32_t level = (uint32_t)std::clamp(env_int("RX_VK_RT_OMM_LEVEL", 3), 3, 5);
    return level;
}

/// Right after a fallback mesh draw of the pre-pass was recorded: its records, still the draw's, into world-space triangles
/// A mesh draw's bottom level is kept from an earlier frame this frame: built again every RX_VK_RT_MESH_EVERY frames only, each
/// draw in its own frame of them (built every frame Kokiri's 24 draws, 116k triangles, cost 2.2 ms of GPU a frame, the scene
/// part's largest cost, and the grass a frame or three old is the same grass but for the wind's sway)
bool mesh_kept(const State& S, const MeshEntry& e, uint64_t frame) {
    static const uint32_t every = (uint32_t)std::clamp(env_int("RX_VK_RT_MESH_EVERY", 4), 1, 16);
    return every > 1 && e.b.as && e.b.built && (frame + e.slot) % every != 0 && frame - e.b.built < 2 * every && !S.log_frame;
}

/// A mesh draw of the game's static shadow map (drawn once, while its area loads: scene_note_draw): its triangles for the
/// area. No top level is built in a loading frame and the draw's count is not known to the CPU, so they do not go to the
/// frame's arena: rt_scene_mesh.comp reserves their place in a pool itself (and their opacity states', a card's), says it in
/// the draw's count slot, and the bottom level is built from there once the slot is read back (scene_tlas). By the map's own
/// camera, as a cascade's draw. kStaticCorners: the most corners a draw may have
constexpr uint32_t kStaticCorners = 3 * 600000;
bool make_pool(State& S) {
    if (S.pool_tried) return S.pool != VK_NULL_HANDLE;
    S.pool_tried = true;
    static const uint64_t want = (uint64_t)std::clamp(env_int("RX_VK_RT_STATIC_MESH_MB", 192), 16, 2048) << 20;
    if (!create_device_buffer(want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                        (omm_ok ? VK_BUFFER_USAGE_MICROMAP_BUILD_INPUT_READ_ONLY_BIT_EXT : 0),
                              S.pool, S.pool_memory))
        return S.pool = VK_NULL_HANDLE, false;
    S.pool_address = address_of(S.pool), S.pool_bytes = want;
    logf("vk: rt scene: the static shadow map's mesh draws are kept in a pool of %llu MB", (unsigned long long)(want >> 20));
    return true;
}

/// (ours, not #727's) A static shadow map's mesh draw, on a device with no micromaps: the bits and the exact test's coordinates of its cards, as a frame's cards get them
/// (capture_mesh), from the records of this capture, for the first kStaticCardTris triangles (the draw's count is read back four frames on; a triangle past them stays
/// whole). Its mask and class are as they were: only the alpha of the instance changes. why: kBits, or what kept it whole (kPooled: no texture to cut by)
constexpr uint32_t kStaticCardTris = 16384;
hit::Region static_cards_alpha(State& S, VkCommandBuffer cmd, uint64_t key, uint64_t records, uint32_t words, uint64_t frame, hit::Why* why) {
    *why = hit::Why::kPooled;
    if (!S.mesh_uv) return {};
    VkImageView alpha = VK_NULL_HANDLE;
    nvn_tex nt;
    nvn_view nv;
    bool has_view = false;
    if (S.mesh_tex && texture_of(static_cast<int>(S.mesh_tex & 0xFFFFF), &nt, &nv, &has_view))
        if (Texture* t = texture_get(&nt, true)) alpha = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
    const bool shape = !alpha && S.mesh_shape;
    if (!alpha && !shape) return {};
    static const float threshold = getenv("RX_VK_RT_OMM_ALPHA") ? static_cast<float>(atof(getenv("RX_VK_RT_OMM_ALPHA"))) : 0.5f;
    hit::MeshBake mb;
    mb.records = records, mb.words = words, mb.uv = S.mesh_uv, mb.level = hit::mesh_level(), mb.prims = kStaticCardTris;
    mb.threshold = shape ? S.mesh_threshold : threshold, mb.shape = shape, mb.alpha = alpha;
    const hit::Region r = hit::mesh_bake(cmd, key, mb, frame, why);
    if (r && alpha && S.mesh_tex && hrec::cards_wanted()) hrec::card_capture(cmd, key, records, words, S.mesh_uv, kStaticCardTris, S.mesh_tex, frame);
    return r;
}

void capture_static_mesh(State& S, VkCommandBuffer cmd, const Program& p) {
    const uint64_t records = fallback_records_now();
    if (!records || !p.fallback_record_words || p.fallback_topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || !make_mesh(S) || !make_pool(S)) return;
    float c[0xb0 / 4], vp[16];
    if (!S.mesh_block || !ub_read(S.mesh_block, c, sizeof c)) return;
    const float* proj = c + 0x70 / 4;
    const float view[16] = {c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], 0, 0, 0, 1};
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            float sum = 0;
            for (int i = 0; i < 4; i++) sum += proj[r * 4 + i] * view[i * 4 + k];
            if (!std::isfinite(sum)) return;
            vp[r * 4 + k] = sum;
        }
    MeshPush mp{};
    if (!invert4(vp, mp.inv_vp)) return;
    const uint64_t pk = mix(p.key, 0x57a71c57ull), key = mix(pk, S.static_mesh_nth[pk]++);
    MeshEntry& e = S.meshes[key];
    if (e.pooled) return;   // (taken already)
    if (!e.slot) {
        e.slot = take_mesh_slot(S);
        if (!e.slot) { S.st_noslot++, S.tot_noslot++; return; }
    }
    const uint64_t frame = texture_frame_no();
    e.cascade = true, e.pooled = true, e.captured = frame, e.ccw = S.mesh_ccw, e.program = p.key, e.cap = 0;
    e.alpha_why = hit::Why::kPooled;   // (its cards, where it has any, are cut by micromaps alone: the pool's states are not the arena's bits)
    // (a card: as capture_mesh has it)
    VkImageView alpha = VK_NULL_HANDLE;
    if (S.mesh_uv && S.mesh_tex && make_omm(S)) {
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (texture_of((int)(S.mesh_tex & 0xFFFFF), &nt, &nv, &has_view))
            if (Texture* t = texture_get(&nt, true)) alpha = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
    }
    const bool shape = !alpha && S.mesh_shape && S.mesh_uv && make_omm(S) && S.omm_shape;
    e.cards = alpha != VK_NULL_HANDLE || shape;
    const uint32_t omm_words = (1u << (2 * mesh_omm_level())) / 32;
    const uint64_t slot = S.mesh_counts_address + (uint64_t)e.slot * kMeshSlotWords * 4;
    mp.records = records, mp.count = slot, mp.words = p.fallback_record_words, mp.pos = 1;
    mp.pool = S.pool_address, mp.pool_bytes = (uint32_t)std::min<uint64_t>(S.pool_bytes, 0xffffffffull);
    end_pass(cmd);
    if (S.pool_reset) vkCmdFillBuffer(cmd, S.pool, 0, 16, 16), S.pool_reset = false;   // (the bytes used: after this word and its row)
    full_barrier(cmd, "barrier (rt scene: before a static mesh draw's records are read)");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.mesh);
    mp.header = 8 | 0x40000000u | 0x20000000u, mp.cap = e.cards ? omm_words * 4 + 8 : 0;   // (the reservation)
    vkCmdPushConstants(cmd, S.mesh_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof mp, &mp);
    vkCmdDispatch(cmd, 1, 1, 1);
    full_barrier(cmd, "barrier (rt scene: a static mesh draw's place taken)");
    mp.header = 8 | 0x40000000u, mp.cap = kStaticCorners;
    vkCmdPushConstants(cmd, S.mesh_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof mp, &mp);
    vkCmdDispatch(cmd, (kStaticCorners + 63) / 64, 1, 1);
    full_barrier(cmd, "barrier (rt scene: a static mesh draw's triangles written)");
    if (e.cards) {
        static const float threshold = getenv("RX_VK_RT_OMM_ALPHA") ? (float)atof(getenv("RX_VK_RT_OMM_ALPHA")) : 0.5f;
        OmmPush op{};
        op.records = records, op.data = S.pool_address, op.triangles = slot;
        op.words = p.fallback_record_words, op.count = kStaticCorners / 3, op.uv = S.mesh_uv, op.header = 8 | 0x8000u | mesh_omm_level() << 16;
        op.lod = 0.0f, op.threshold = shape ? S.mesh_threshold : threshold;
        if (shape) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm_shape);
        } else {
            const VkDescriptorImageInfo ii{S.mips, alpha, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm_layout, 0, 1, &w);
        }
        vkCmdPushConstants(cmd, S.omm_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof op, &op);
        vkCmdDispatch(cmd, (op.count + 63) / 64, 1, 1);
        full_barrier(cmd, "barrier (rt scene: a static mesh draw's opacity written)");
    }
    if (scene_alpha() && !e.cards) e.alpha = static_cards_alpha(S, cmd, key, records, p.fallback_record_words, frame, &e.alpha_why);   // (ours, not #727's: no micromaps)
    descriptors_disturbed();
    S.static_mesh_keys.push_back(key);
    S.static_mesh_done++;
}

/// (ours, not #727's) cascut=0|1, RX_VK_RT_CASCADE_CUT (default OFF; the candidate lines say what each cascade mesh draw is): a cascade's mesh draw (the game's own cards for the sun) whose program cuts out and whose cut was not baked is solid to a ray: a blocker instead of a caster, which the sun's rays from near the camera do not take (the camera's own model of the tree is there); far ones still shadow
bool cascut_on() {
    static const bool env = env_int("RX_VK_RT_CASCADE_CUT", 0) != 0;
    const int word = casters::cascut_word();
    return word >= 0 ? word != 0 : env;
}
bool cascut_blocks(const MeshEntry& e) {
    if (!e.cut_failed || !cascut_on()) return false;
    st().st_cas_cut++, st().tot_cas_cut++;
    return true;
}

/// (ours, not #727's) Whether the program's fragment stage cuts out: it discards and samples a 2D colour texture (the rule note_draw's cutout follows with RX_VK_RT_CUTOUT=1)
bool program_cuts(const Program& p) {
    for (const Stage& st : p.stages) {
        if (st.nvn_stage != 1 || !st.info.uses_demote_to_helper_invocation) continue;
        for (const auto& td : st.info.texture_descriptors)
            if (td.type == Shader::TextureType::Color2D) return true;
    }
    return false;
}

void capture_mesh(State& S, VkCommandBuffer cmd, const Program& p) {
    S.native_pending = false;   // (its draw is counted here)
    if (S.mesh_static) return capture_static_mesh(S, cmd, p);
    const uint64_t records = fallback_records_now();
    if (!records || !p.fallback_record_words || p.fallback_topology != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST || !S.cam.valid || !make_mesh(S)) return;
    // (a cascade's draw: by that pass's camera, the projection at 0x70 of its block times the view at its head, as the vertex
    // stages of the cascades' models multiply them. Counted apart from the scene's draws of the same program: those come and
    // go with the camera's culling)
    float vp[16];
    const uint64_t pk = S.mesh_cascade ? mix(p.key, 0xca5cadeull) : p.key;
    if (S.mesh_cascade) {
        float c[0xb0 / 4];
        if (!S.mesh_block || !ub_read(S.mesh_block, c, sizeof c)) return;
        const float* proj = c + 0x70 / 4;
        if (S.log_frame) {
            char line[1400];
            int n = snprintf(line, sizeof line, "vk: rt scene log: cascade block %#llx for %016llx:", (unsigned long long)S.mesh_block, (unsigned long long)p.key);
            for (int i = 0; i < 0xb0 / 4 && n < 1300; i++) n += snprintf(line + n, sizeof line - n, "%s%.5g", i % 4 ? " " : " | ", c[i]);
            logf("%s", line);
        }
        const float view[16] = {c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], 0, 0, 0, 1};
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++) {
                float sum = 0;
                for (int i = 0; i < 4; i++) sum += proj[r * 4 + i] * view[i * 4 + k];
                if (!std::isfinite(sum)) return;
                vp[r * 4 + k] = sum;
            }
    } else {
        std::memcpy(vp, S.cam.vp, sizeof vp);
    }
    MeshEntry& e = S.meshes[mix(pk, S.mesh_nth[pk]++)];
    e.cascade = S.mesh_cascade;
    if (!e.slot) {
        e.slot = take_mesh_slot(S);
        if (!e.slot) { S.st_noslot++, S.tot_noslot++; return; }
    }
    // (a draw's bottom level is built again every few frames only, each draw in its own frame of them: built every frame
    // Kokiri's 24 draws (116k triangles) cost 2.2 ms of GPU a frame, the scene part's largest cost by far, and the grass a
    // frame or three old is the same grass but for the wind's sway. RX_VK_RT_MESH_EVERY=1: every frame)
    e.ccw = S.mesh_ccw, e.program = p.key;
    const uint64_t frame = texture_frame_no();
    if (mesh_kept(S, e, frame)) {
        MeshDraw kept{mix(pk, S.mesh_nth[pk] - 1), 0, e.cap, e.cards, 0, true};
        S.mesh_draws.push_back(kept);
        S.st_mesh_kept++;
        return;
    }
    // (the corners it is sized for: a quarter more than the draw's last count known, by steps, so it is not made again each frame)
    invalidate_mapped(S.mesh_counts_memory, kMeshSlots * kMeshSlotWords * 4);
    const uint32_t* slot = S.mesh_counts_map + (size_t)e.slot * kMeshSlotWords;
    const uint32_t seen = std::min<uint32_t>(slot[0], 3u << 20);
    if (S.log_frame) {   // (the draw's records as last read back, to find what its lines are)
        char line[1800];
        int n = snprintf(line, sizeof line, "vk: rt scene log: mesh %016llx: %u words a record, %u corners, uv word %u, alpha texture %x;",
                         (unsigned long long)p.key, p.fallback_record_words, seen, S.mesh_uv, S.mesh_tex);
        for (const Stage& st : p.stages) {
            n += snprintf(line + n, sizeof line - n, " stage %d/%x stores", st.nvn_stage, (unsigned)st.vk_stage);
            for (size_t a = 0; a < 512 && n < 600; a++)
                if (st.info.stores.mask[a]) n += snprintf(line + n, sizeof line - n, " %zu", a);
            n += snprintf(line + n, sizeof line - n, "; loads");
            for (size_t a = 0; a < 512 && n < 900; a++)
                if (st.info.loads.mask[a]) n += snprintf(line + n, sizeof line - n, " %zu", a);
            n += snprintf(line + n, sizeof line - n, "; tex");
            for (const auto& td : st.info.texture_descriptors) n += snprintf(line + n, sizeof line - n, " %d", (int)td.type);
            n += snprintf(line + n, sizeof line - n, ";");
        }
        for (uint32_t c = 0; c < 3; c++) {
            n += snprintf(line + n, sizeof line - n, " | corner %u:", c);
            for (uint32_t i = 0; i < std::min<uint32_t>(p.fallback_record_words, 40) && n < 1700; i++) {
                float f;
                std::memcpy(&f, &slot[1 + c * 40 + i], 4);
                n += snprintf(line + n, sizeof line - n, " %.4g", f);
            }
        }
        logf("%s", line);
    }
    uint32_t want = seen + seen / 4 + 3 * 256;
    want = (want + 3 * 1024 - 1) / (3 * 1024) * (3 * 1024);
    if (!e.cap) want = std::max<uint32_t>(want, 3 * 16384);   // (not known yet)
    // (a card: the texture coordinates' word and the alpha texture were found when the draw was noted)
    VkImageView alpha = VK_NULL_HANDLE;
    if (S.mesh_uv && S.mesh_tex && (make_omm(S) || scene_alpha())) {
        nvn_tex nt;
        nvn_view nv;
        bool has_view = false;
        if (texture_of((int)(S.mesh_tex & 0xFFFFF), &nt, &nv, &has_view))
            if (Texture* t = texture_get(&nt, true)) {
                VkFormat vf = VK_FORMAT_UNDEFINED;
                alpha = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample, &vf);
                // (its material: the array whose alpha cuts the cards is their albedo, when its view is an sRGB one)
                if (alpha && !e.material && is_srgb(vf)) {
                    const auto known = S.tex_slot.find(t->id);
                    if (known != S.tex_slot.end()) {
                        e.material = known->second;
                    } else if (S.materials_next < kMaterials) {
                        e.material = S.materials_next++;
                        S.tex_slot[t->id] = e.material;
                        S.mean_jobs.push_back({e.material, nt, nv, has_view, true});
                        S.st_mat[5]++;
                    }
                }
            }
    }
    const bool shape = !alpha && S.mesh_shape && S.mesh_uv && (make_omm(S) || scene_alpha()) && (S.omm_shape || scene_alpha());
    const bool cards = alpha != VK_NULL_HANDLE || shape;
    e.cut_failed = !cards && e.cascade && program_cuts(p);   // (ours, not #727's: cascut)
    if (e.cascade) {   // (each cascade mesh draw's program told once: cards or solid, whether its program cuts out, what the rule says)
        const cut_rules::Cascade cv = cut_rules::cascade_verdict(true, cards, program_cuts(p), cascut_on());
        if (S.cascade_told.size() < 24 && S.cascade_told.insert(p.key).second)
            logf("vk: rt scene: a cascade's mesh draw, program %016llx, %u triangles: cards %d, its program cuts out %d, why not baked: %d; verdict: %s", static_cast<unsigned long long>(p.key), e.cap / 3, cards ? 1 : 0, program_cuts(p) ? 1 : 0, static_cast<int>(e.alpha_why), cut_rules::cascade_name(cv));
    }
    if (want > e.cap || want * 2 < e.cap || cards != e.cards) {
        drop_blas(S, e.b);
        drop_micromap(S, e);
        e.cap = want, e.cards = cards;
    }
    const uint64_t bytes = ((uint64_t)e.cap * 12 + 15) & ~15ull;
    MeshPush mp{};
    if (S.mesh_arena_used + bytes > S.mesh_arena_bytes || !invert4(vp, mp.inv_vp)) return;
    e.alpha = {};   // (made again below with this capture's triangles)
    e.alpha_why = cards ? hit::Why::kNotBaked : S.mesh_uv ? hit::Why::kNoTexture : hit::Why::kSolidMesh;
    mp.records = records, mp.result = S.mesh_arena_address + S.mesh_arena_used, mp.count = S.mesh_counts_address + (uint64_t)e.slot * kMeshSlotWords * 4;
    mp.words = p.fallback_record_words, mp.cap = e.cap, mp.header = 8;
    mp.pos = 1;   // (the lines are in attribute order, the position's first: after the validity word)
    end_pass(cmd);
    full_barrier(cmd, "barrier (rt scene: before a mesh draw's records are read)");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.mesh);
    vkCmdPushConstants(cmd, S.mesh_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof mp, &mp);
    vkCmdDispatch(cmd, (e.cap + 63) / 64, 1, 1);
    full_barrier(cmd, "barrier (rt scene: a mesh draw's triangles written)");
    descriptors_disturbed();
    MeshDraw md{mix(pk, S.mesh_nth[pk] - 1), S.mesh_arena_used, e.cap, false, 0};
    if (e.cascade) S.st_mesh_cascade++;
    const uint32_t omm_words = (1u << (2 * mesh_omm_level())) / 32;
    const uint64_t obytes = (((uint64_t)e.cap / 3 * (omm_words * 4 + 8)) + 15) & ~15ull;
    static const float alpha_threshold = getenv("RX_VK_RT_OMM_ALPHA") ? static_cast<float>(atof(getenv("RX_VK_RT_OMM_ALPHA"))) : 0.5f;
    if (cards && scene_alpha()) {   // (no micromaps: the same states, into the arena of bits that lasts as long as the bottom level)
        hit::MeshBake mb;
        mb.records = records, mb.words = p.fallback_record_words, mb.uv = S.mesh_uv, mb.level = hit::mesh_level(), mb.prims = e.cap / 3;
        mb.threshold = shape ? S.mesh_threshold : alpha_threshold, mb.shape = shape, mb.alpha = alpha;
        e.alpha = hit::mesh_bake(cmd, md.key, mb, frame, &e.alpha_why);
        md.cards = static_cast<bool>(e.alpha);
        if (md.cards) S.st_cards++;
    } else if (cards && S.omm_arena_used + obytes <= S.omm_arena_bytes) {
        // (the same records once more: each triangle's 64 states and its VkMicromapTriangleEXT)
        static const float threshold = getenv("RX_VK_RT_OMM_ALPHA") ? (float)atof(getenv("RX_VK_RT_OMM_ALPHA")) : 0.5f;
        OmmPush op{};
        op.records = records, op.data = S.omm_arena_address + S.omm_arena_used, op.triangles = op.data + (uint64_t)e.cap / 3 * omm_words * 4;
        op.words = p.fallback_record_words, op.count = e.cap / 3, op.uv = S.mesh_uv, op.header = 8 | mesh_omm_level() << 16, op.lod = 0.0f;
        op.threshold = shape ? S.mesh_threshold : threshold;
        if (shape) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm_shape);
        } else {
            const VkDescriptorImageInfo ii{S.mips, alpha, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.omm_layout, 0, 1, &w);
        }
        vkCmdPushConstants(cmd, S.omm_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof op, &op);
        vkCmdDispatch(cmd, (op.count + 63) / 64, 1, 1);
        full_barrier(cmd, "barrier (rt scene: a mesh draw's opacity written)");
        descriptors_disturbed();
        md.cards = true, md.omm = S.omm_arena_used;
        S.omm_arena_used += obytes;
        S.st_cards++;
    }
    if (hrec::cards_wanted())   // (ours, not #727's: the cards' coordinates kept for the hit shader, or what the draw was, vk_rt_hitmesh.h)
        hrec::card_capture(cmd, md.key, records, p.fallback_record_words, alpha ? S.mesh_uv : 0, e.cap / 3, alpha ? S.mesh_tex : 0, frame, p.key);
    S.mesh_draws.push_back(md);
    S.mesh_arena_used += bytes;
    S.st_mesh++, S.st_mesh_tris += seen / 3, S.st_mesh_cap += e.cap / 3;
}

// ---- draws captured by transform feedback ------------------------------------------------------------------------------
/// A vertex stage's SPIR-V with its position captured: the TransformFeedback capability, the Xfb execution mode, and the
/// position (a variable or a block's member decorated BuiltIn Position) at offset 0 of buffer 0, 16 bytes a vertex
bool xfb_patch(std::vector<uint32_t>& w) {
    if (w.size() < 6 || w[0] != 0x07230203) return false;
    size_t caps_end = 5, modes_at = 0, pos_at = 0;
    uint32_t entry = 0, pos_id = 0, pos_member = 0;
    bool has_cap = false, member = false;
    for (size_t i = 5; i < w.size();) {
        const uint32_t op = w[i] & 0xffff, n = w[i] >> 16;
        if (!n || i + n > w.size()) return false;
        if (op == 17) {   // (OpCapability)
            has_cap |= w[i + 1] == 53;
            caps_end = i + n;
        } else if (op == 15) {   // (OpEntryPoint: the vertex stage's)
            if (w[i + 1] == 0) entry = w[i + 2];
            modes_at = i + n;
        } else if (op == 16 || op == 331) {   // (OpExecutionMode, OpExecutionModeId)
            modes_at = i + n;
        } else if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 0) {   // (OpDecorate id BuiltIn Position)
            pos_at = i + n, pos_id = w[i + 1], member = false;
        } else if (op == 72 && n >= 5 && w[i + 3] == 11 && w[i + 4] == 0) {   // (OpMemberDecorate type member BuiltIn Position)
            pos_at = i + n, pos_id = w[i + 1], pos_member = w[i + 2], member = true;
        } else if (op == 54) {   // (OpFunction: the declarations are over)
            break;
        }
        i += n;
    }
    if (!entry || !pos_at || !modes_at || pos_at < modes_at) return false;
    std::vector<uint32_t> dec;
    for (const uint32_t d : {35u, 36u, 37u}) {   // (Offset 0, XfbBuffer 0, XfbStride 16)
        const uint32_t value = d == 37 ? 16u : 0u;
        if (member) dec.insert(dec.end(), {(5u << 16) | 72u, pos_id, pos_member, d, value});
        else dec.insert(dec.end(), {(4u << 16) | 71u, pos_id, d, value});
    }
    w.insert(w.begin() + (ptrdiff_t)pos_at, dec.begin(), dec.end());   // (from the back: the places before stay)
    const uint32_t mode[3] = {(3u << 16) | 16u, entry, 11u};         // (OpExecutionMode entry Xfb)
    w.insert(w.begin() + (ptrdiff_t)modes_at, mode, mode + 3);
    if (!has_cap) {
        const uint32_t cap[2] = {(2u << 16) | 17u, 53u};             // (OpCapability TransformFeedback)
        w.insert(w.begin() + (ptrdiff_t)caps_end, cap, cap + 2);
    }
    return true;
}

/// The asked programs' vertex stages read from the program cache, patched and made modules: on a thread of its own (the cache
/// is read whole). A program not kept yet is asked again 180 frames on
/// RX_VK_RT_XFB: 0 no capture; 1 (the default) the capture; 2 a test that makes the capturing vertex stages' SPIR-V and
/// writes it, before and after the patch, into RX_VK_RT_XFB_DUMP (a folder; else the log names them only), and never makes
/// a module of it or draws with it: for spirv-val, without the draws that lost the device (11-16)
int xfb_mode() {
    static const int m = env_int("RX_VK_RT_XFB", 1);
    return m;
}
void xfb_dump(uint64_t id, const char* source, const std::vector<uint32_t>& before, const std::vector<uint32_t>& after) {
    static std::atomic<int> told{0};
    const char* dir = getenv("RX_VK_RT_XFB_DUMP");
    if (dir && *dir) {
        char path[1024];
        snprintf(path, sizeof path, "%s/xfb-%016llx-in.spv", dir, (unsigned long long)id);
        if (FILE* f = fopen(path, "wb")) fwrite(before.data(), 4, before.size(), f), fclose(f);
        snprintf(path, sizeof path, "%s/xfb-%016llx-out.spv", dir, (unsigned long long)id);
        if (FILE* f = fopen(path, "wb")) fwrite(after.data(), 4, after.size(), f), fclose(f);
    }
    if (told++ < 64)
        logf("vk: rt scene: RX_VK_RT_XFB=2: the capturing vertex stage of program id %016llx (%s) written, %zu words before, %zu after%s",
             (unsigned long long)id, source, before.size(), after.size(), dir && *dir ? "" : " (no RX_VK_RT_XFB_DUMP: not written)");
}

/// (the body of xfb_scan, on the calling thread: the preparation's sync scan too, scene_xfb_prepare)
void xfb_scan_run(State& S) {
    {
        std::unordered_set<uint64_t> want;
        {
            std::lock_guard lk(S.xfb_mu);
            for (const auto& [k, m] : S.xfb_modules)
                if (!m.done) want.insert(k);
        }
        std::unordered_map<uint64_t, VkShaderModule> made;
        std::unordered_map<uint64_t, const char*> why;   // (a wanted stage found and not made: what stopped it)
        std::unordered_set<uint64_t> written;            // (RX_VK_RT_XFB=2: written once, never asked again)
        std::mutex mu;
        program_cache_each([&](const KeptProgram& k) {
            const uint64_t id = mix(k.key, k.variant);
            if (!want.count(id)) return;
            const auto stopped = [&](const char* what) {
                std::lock_guard lk(mu);
                why[id] = what;
            };
            bool vertex = false;
            for (const auto& st : k.stages) {
                if (st.first != VK_SHADER_STAGE_VERTEX_BIT) continue;
                vertex = true;
                std::vector<uint32_t> spv = st.second;
                if (!xfb_patch(spv)) {
                    stopped("its vertex stage's position was not found in the SPIR-V");
                    break;
                }
                if (xfb_mode() == 2) {   // (the test: written, never made)
                    xfb_dump(id, "from the cache file", st.second, spv);
                    stopped("written for the test (RX_VK_RT_XFB=2), not made");
                    std::lock_guard lk(mu);
                    written.insert(id);
                    break;
                }
                VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
                mi.codeSize = spv.size() * 4, mi.pCode = spv.data();
                VkShaderModule m{};
                if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) {
                    stopped("the patched module was refused");
                    break;
                }
                std::lock_guard lk(mu);
                VkShaderModule& slot = made[id];
                if (slot) vkDestroyShaderModule(dev.device, slot, nullptr);   // (two records of one variant: the later one)
                slot = m;
                break;
            }
            if (!vertex) stopped("the kept program has no vertex stage");
        });
        const uint64_t frame = texture_frame_no();
        size_t got = 0;
        std::lock_guard lk(S.xfb_mu);
        for (const uint64_t id : want) {
            State::XfbModule& m = S.xfb_modules[id];
            const auto it = made.find(id);
            if (it != made.end()) {
                m.module = it->second, m.done = true, got++;
                continue;
            }
            m.retry = frame + (written.count(id) ? 100000 : 180);   // (as scene_xfb_module's test path: not written again)
            const auto w = why.find(id);
            static std::atomic<int> told{0};
            if (told++ < 24)
                logf("vk: rt scene: no capturing vertex stage for program id %016llx: %s", (unsigned long long)id,
                     w != why.end() ? w->second : "not in the program cache (this key and variant), asked again later");
        }
        S.xfb_scanning = false;
        logf("vk: rt scene: %zu of %zu vertex stages made to capture their positions (transform feedback)", got, want.size());
    }
}
void xfb_scan(State& S) {
    std::thread([&S] { xfb_scan_run(S); }).detach();
}

bool make_xfb(State& S) {
    if (S.xfb_tried) return S.xfb != VK_NULL_HANDLE;
    S.xfb_tried = true;
    static const uint64_t want = (uint64_t)std::clamp(env_int("RX_VK_RT_XFB_MB", 16), 1, 256) << 20;
    if (!xfb_ok || !make_mesh(S) ||
        !create_device_buffer(want, VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              S.xfb, S.xfb_memory))
        return S.xfb = VK_NULL_HANDLE, false;
    S.xfb_address = address_of(S.xfb), S.xfb_bytes = want;
    logf("vk: rt scene: draws of unknown vertex rules are captured by transform feedback (%llu MB)", (unsigned long long)(want >> 20));
    return true;
}

/// A draw the notes cannot place (instanced, a layout of another family): taken by transform feedback when its vertex stage is
/// of the particles' family: its uniform buffer 13 holds the pass's view (floats 16 to 31) and projection (32 to 47), both
/// column major, read from the stages of the Lost Woods' falling leaves (e5d0b50dac040b67, 962f21bb3f31cb13). On the frames
/// its bottom level is kept nothing is asked. True: taken (kept, or its capture asked for)
void log_candidate(const NvnState& s, const Program& p, const DrawArgs& d, Reason why);
/// The capture this thread's last draw asked for (xfb_note), taken by the same thread's draw (scene_xfb_wanted, then
/// rt_xfb_capture into that draw's own cmd): one a thread, as xfb_wanted, so with RX_VK_PARALLEL's workers one worker's note
/// is never taken by another's draw
thread_local State::XfbPending xfb_pending;
bool xfb_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, uint64_t frame) {
    // (off by default since 11-16: the device was lost in the Market on the run's first capture of two particle draws; until
    // the cause is found and fixed, RX_VK_RT_XFB=1 turns it on to test)
    static const bool on = xfb_mode() != 0;
    if (!on || !xfb_ok || d.mesh || !d.indexed || d.indirect || d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES || d.count < 3 ||
        d.instances < 1 || d.instances > 4096 || (uint64_t)d.count * (uint64_t)d.instances > 300000)
        return false;
    const Stage* vs = nullptr;
    for (const Stage& st : p.stages) {
        // (the Xfb mode is the last stage before the rasterizer's: with a tessellation or geometry stage after the vertex
        // stage, the patched vertex stage would not be)
        if (st.vk_stage & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT))
            return false;
        if (st.nvn_stage == 0) vs = &st;
    }
    if (!vs || !(vs->info.constant_buffer_mask & (1u << 13)) || vs->info.constant_buffer_used_sizes[13] < 192) return false;
    const nvn_p_bind_buf& block = s.ubo[0][10];
    float c[48];
    if (!block.addr || block.size < sizeof c || !ub_read(block.addr, c, sizeof c)) return false;
    State::XfbPending x;
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            float sum = 0;
            for (int i = 0; i < 4; i++) sum += c[32 + i * 4 + r] * c[16 + k * 4 + i];   // (P(r, i) V(i, k))
            if (!std::isfinite(sum)) return false;
            x.vp[r * 4 + k] = sum;
        }
    float inv[16];
    if (!invert4(x.vp, inv) || !make_xfb(S)) return false;
    const uint64_t pk = mix(p.key, 0xfeedbacc0ull);
    const auto it = S.meshes.find(mix(pk, S.mesh_nth[pk]));
    if (it != S.meshes.end() && it->second.slot && mesh_kept(S, it->second, frame)) {
        const MeshEntry& e = it->second;
        MeshDraw kept{mix(pk, S.mesh_nth[pk]++), 0, e.cap, e.cards, 0, true};
        S.mesh_draws.push_back(kept);
        S.st_mesh_kept++;
        return true;
    }
    x.on = true, x.pk = pk, x.corners = (uint32_t)d.count / 3 * 3 * (uint32_t)d.instances, x.ccw = s.poly.front == NVN_FRONT_FACE_CCW;
    xfb_pending = x;
    xfb_wanted = true;
    if (S.xfb_told.size() < 24 && S.xfb_told.insert(p.key).second)
        logf("vk: rt scene: a draw of a sun cascade taken by transform feedback (program id %016llx), next line:",
             (unsigned long long)mix(p.key, p.variant)),
            log_candidate(s, p, d, R_CAPTURE);
    return true;
}

constexpr uint64_t kLeafCorners = 3 * 100000;           // (the most corners a leaf draw may have)
constexpr uint64_t kLeafIndexBytes = kLeafCorners / 3 * 2;  // (16-bit micromap indices, one a triangle)
/// The falling leaves' arena (32 MB, RX_VK_RT_LEAF_MB) and the micromaps' index stream (0, 1, 0, 1 ... as 16-bit indices: a
/// quad's two triangles over and over), once
bool make_leaf(State& S) {
    if (S.leaf_tried) return S.leaf_arena != VK_NULL_HANDLE;
    S.leaf_tried = true;
    static const uint64_t want = (uint64_t)std::clamp(env_int("RX_VK_RT_LEAF_MB", 32), 1, 256) << 20;
    if (!create_device_buffer(want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                              S.leaf_arena, S.leaf_arena_memory, true))
        return S.leaf_arena = VK_NULL_HANDLE, false;
    if (!create_device_buffer(kLeafIndexBytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                                   VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              S.leaf_index, S.leaf_index_memory)) {
        destroy_buffer(S.leaf_arena, S.leaf_arena_memory);
        S.leaf_index = VK_NULL_HANDLE;
        return S.leaf_arena = VK_NULL_HANDLE, false;
    }
    S.leaf_arena_address = address_of(S.leaf_arena), S.leaf_arena_bytes = want, S.leaf_index_address = address_of(S.leaf_index);
    logf("vk: rt scene: the falling leaves are captured for the sun's rays (%llu MB)", (unsigned long long)(want >> 20));
    return true;
}

/// A falling leaf's draw (leaf_program): an instanced quad the vertex stage places from the game's particle buffers, so taken
/// by transform feedback (xfb_note's family: the camera in uniform buffer 13), every frame. Its quad's cut: the draw's
/// coordinates (its first two-component attribute of a known format, not per instance), its index stream and its
/// fragment stage's first 2D texture (the leaf, its alpha). Off with RX_VK_RT_LEAF_PROGS=none; needs transform feedback
void leaf_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, uint64_t frame) {
    if (!xfb_ok || d.mesh || !d.indexed || d.indirect || d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES || d.count < 3 || d.instances < 1 ||
        (uint64_t)d.count * (uint64_t)d.instances > kLeafCorners)
        return;
    const Stage* vs = nullptr;
    const Stage* fs = nullptr;
    for (const Stage& st : p.stages) {
        if (st.vk_stage & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT))
            return;
        if (st.nvn_stage == 0) vs = &st;
        if (st.nvn_stage == 1) fs = &st;
    }
    static std::atomic<int> refused{0};
    if (!vs || !(vs->info.constant_buffer_mask & (1u << 13)) || vs->info.constant_buffer_used_sizes[13] < 192) {
        if (refused++ < 4)
            logf("vk: rt scene: a falling leaf's draw not taken: its vertex stage has no camera block (uniform buffer 13: %u bytes)",
                 vs ? vs->info.constant_buffer_used_sizes[13] : 0u);
        return;
    }
    const nvn_p_bind_buf& block = s.ubo[0][10];
    float c[48];
    if (!block.addr || block.size < sizeof c || !ub_read(block.addr, c, sizeof c)) return;
    State::XfbPending x;
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            float sum = 0;
            for (int i = 0; i < 4; i++) sum += c[32 + i * 4 + r] * c[16 + k * 4 + i];
            if (!std::isfinite(sum)) return;
            x.vp[r * 4 + k] = sum;
        }
    float inv[16];
    if (!invert4(x.vp, inv) || !make_xfb(S) || !make_leaf(S)) return;
    // (the quad's cut, keyed by its coordinates, indices and texture; made once in scene_tlas)
    static const bool cuts = env_int("RX_VK_RT_LEAF_CUT", 1) != 0;
    uint64_t cut_key = 0;
    if (cuts && omm_ok && fs && d.count <= 3 * 64) {
        Cut k;
        for (int i = 0; i < s.nvattr && i < 16 && !k.format; i++) {
            const nvn_va_st a = attr(s, i);
            if (a.fmt != NVN_FORMAT_RG16F && a.fmt != NVN_FORMAT_RG16 && a.fmt != NVN_FORMAT_RG16SN && a.fmt != NVN_FORMAT_RG32F && a.fmt != NVN_FORMAT_RG8)
                continue;
            const uint32_t stream = a.stream & 15;
            if (!s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor || s.vbuf[stream].size < (uint64_t)a.offset + 8)
                continue;
            k.buf = s.vbuf[stream].address, k.size = s.vbuf[stream].size, k.stride = s.vstream[stream].stride, k.offset = a.offset;
            k.format = a.fmt;
        }
        const Shader::TextureDescriptor* td = nullptr;
        for (const auto& t : fs->info.texture_descriptors)
            if (t.type == Shader::TextureType::Color2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
        if (td) k.tex = stage_cbuf_word(s, *fs, td->cbuf_index, td->cbuf_offset);
        if (k.format && (k.tex & 0xFFFFF) && d.ibuf) {
            cut_key = mix(mix(mix(mix(k.buf, k.offset), d.ibuf), k.tex), (uint64_t)d.count);
            State::LeafCut& lc = S.leaf_cuts[cut_key];
            if (!lc.prims) lc.c = k, lc.ibuf = d.ibuf, lc.itype = (uint32_t)d.itype, lc.prims = (uint32_t)d.count / 3, lc.base_vertex = (uint32_t)std::max(0, d.base_vertex);
        }
    }
    x.on = true, x.pk = mix(p.key, 0x1eaf1eafull), x.corners = (uint32_t)d.count / 3 * 3 * (uint32_t)d.instances;
    x.ccw = s.poly.front == NVN_FRONT_FACE_CCW, x.leaf = true, x.leaf_cut = cut_key;
    xfb_pending = x;
    xfb_wanted = true;
    S.st_leaves++;
    if (S.xfb_told.size() < 24 && S.xfb_told.insert(mix(p.key, 0x1eaf)).second)
        logf("vk: rt scene: a falling leaf's draw taken by transform feedback (program id %016llx, its quad's cut %s), next line:",
             (unsigned long long)mix(p.key, p.variant), cut_key ? "known" : "not known: whole quads"),
            log_candidate(s, p, d, R_CAPTURE);
    (void)frame;
}

/// RX_VK_RT_ALPHA_SKINNED=0: the skinned cut-outs (hair, straps) stay whole. A skinned draw's triangles and their coordinates are the model's,
/// whatever the pose, and its bottom level is built from the draw's own index buffer: the bits made for the draw are the bits of every pose
bool skinned_bits() {
    static const bool on = env_int("RX_VK_RT_ALPHA_SKINNED", 1) != 0;
    return on && scene_alpha();
}

/// An alpha-tested draw's cut, when its program is of the family rt_scene_cut.comp's header tells of
void cut_note(const NvnState& s, const Program& p, Cut& c) {
    static const bool on = env_int("RX_VK_RT_CUT", 1) != 0;
    if (!on || !(omm_ok || scene_alpha()) || s.nvattr <= 8) return;   // (micromaps, or baked bits in the rays: vk_rt_hit.h)
    const nvn_va_st uv = attr(s, 8);
    if (uv.fmt != NVN_FORMAT_RG16F && uv.fmt != NVN_FORMAT_RG16 && uv.fmt != NVN_FORMAT_RG16SN && uv.fmt != NVN_FORMAT_RG32F &&
        uv.fmt != NVN_FORMAT_RG8)
        return;
    const uint32_t stream = uv.stream & 15;
    if (!s.vbuf[stream].address || !s.vstream[stream].stride || s.vstream[stream].divisor || s.vbuf[stream].size < (uint64_t)uv.offset + 8)
        return;
    Cut k;
    for (const Stage& st : p.stages) {
        const bool block = (st.info.constant_buffer_mask & (1u << 5)) != 0;
        if (st.nvn_stage == 0 && block && st.info.constant_buffer_used_sizes[5] >= 24) {
            // (the material block's head, the coordinates' 2 x 3 matrix. The programs that pass the coordinates as they are
            // and read the block for something else were seen only with the identity there)
            float m[6];
            for (uint32_t i = 0; i < 6; i++) {
                const uint32_t w = stage_cbuf_word(s, st, 5, i * 4);
                std::memcpy(&m[i], &w, 4);
            }
            bool fine = (m[0] != 0.0f || m[2] != 0.0f) && (m[1] != 0.0f || m[3] != 0.0f);
            for (float f : m) fine = fine && std::isfinite(f);
            if (fine) std::memcpy(k.m, m, sizeof m);
        } else if (st.nvn_stage == 1) {
            const Shader::TextureDescriptor* td = nullptr;
            for (const auto& t : st.info.texture_descriptors)
                if (t.type == Shader::TextureType::Color2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
            if (td) k.tex = stage_cbuf_word(s, st, td->cbuf_index, td->cbuf_offset);
            if (block && st.info.constant_buffer_used_sizes[5] >= 0x1b4) {   // (the threshold: `alpha < c5[108]` discards)
                const uint32_t w = stage_cbuf_word(s, st, 5, 0x1b0);
                float f;
                std::memcpy(&f, &w, 4);
                k.thr_raw = f;   // (ours, not #727's: the word as the draw has it; a word outside (0, 1] is a fade or a pass-all, not "unknown": rt_fade_policy.h)
                const rt_fade::Rule rule = fade::note(f);
                if (rule.known) k.threshold = rule.used;
            }
        }
    }
    if (!(k.tex & 0xFFFFF)) return;
    k.buf = s.vbuf[stream].address, k.size = s.vbuf[stream].size, k.stride = s.vstream[stream].stride, k.offset = uv.offset;
    k.format = uv.fmt;
    c = k;
}

/// A terrain patch's holes. The ground's fragment stages (9be36373b6c47567, 58ad8db34a72f9ec, read from their SPIR-V)
/// discard where the patch's map (an array texture, its first layer, the nearest texel) has red or green over 128 / 255:
/// the mouth of a cave, the floor over an inside (in the Deku Tree the patch lay as a lid across the hall, for every ray).
/// The map's coordinates are the world's x and z through two scales and offsets of the fragment stage's uniform buffer 9
/// (floats 20, 22, 23 and 32, 34, 35). As a Cut: format kHoles, m the world's (x, z) to the map
void holes_note(const NvnState& s, const Program& p, Cut& c) {
    static const bool on = env_int("RX_VK_RT_HOLES", 1) != 0;
    if (!on || (!omm_ok && !(scene_alpha() && holes::wanted()))) return;   // (ours, not #727's: the note is also read for the bits of vk_rt_holes.h)
    for (const Stage& st : p.stages) {
        if (st.nvn_stage != 1 || !st.info.uses_demote_to_helper_invocation) continue;
        if (!(st.info.constant_buffer_mask & (1u << 9)) || st.info.constant_buffer_used_sizes[9] < 36 * 4) return;
        const Shader::TextureDescriptor* td = nullptr;
        for (const auto& t : st.info.texture_descriptors)
            if (t.type == Shader::TextureType::ColorArray2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
        if (!td || st.info.texture_descriptors.size() != 1) return;   // (the pre-pass's stage: the map alone)
        float f[36];
        for (uint32_t i : {20u, 22u, 23u, 32u, 34u, 35u}) {
            const uint32_t w = stage_cbuf_word(s, st, 9, i * 4);
            std::memcpy(&f[i], &w, 4);
            if (!std::isfinite(f[i])) return;
        }
        Cut k;
        k.tex = stage_cbuf_word(s, st, td->cbuf_index, td->cbuf_offset);
        if (!(k.tex & 0xFFFFF) || f[20] * f[32] == 0.0f) return;
        k.m[0] = f[20] * f[32], k.m[1] = 0, k.m[2] = 0, k.m[3] = f[20] * f[32];
        k.m[4] = f[22] * f[32] + f[34], k.m[5] = f[23] * f[32] + f[35];
        k.threshold = 0.501860797405242919921875f;
        k.format = kHoles;
        c = k;
        return;
    }
}

void log_candidate(const NvnState& s, const Program& p, const DrawArgs& d, Reason why) {
    char line[1600];
    int n = snprintf(line, sizeof line, "vk: rt scene log: %-14s prog %016llx vs %016llx prim %d count %d inst %d bv %d it %d mesh %d ind %d",
                     reason_names[why], (unsigned long long)p.key, (unsigned long long)p.codes[0], d.prim, d.count, d.instances,
                     d.base_vertex, d.itype, (int)d.mesh, d.indirect ? 1 : 0);
    for (const Stage& st : p.stages) {
        if (st.nvn_stage != 1) continue;
        n += snprintf(line + n, sizeof line - n, " | fs %016llx a2c %d discard %d tex", (unsigned long long)p.codes[1], (int)s.ms.a2c,
                      (int)st.info.uses_demote_to_helper_invocation);
        for (const auto& td : st.info.texture_descriptors) n += snprintf(line + n, sizeof line - n, " %d", (int)td.type);
    }
    n += snprintf(line + n, sizeof line - n, " | cull %d front %d | %d attrs:", (int)s.poly.cull, (int)s.poly.front, s.nvattr);
    for (int i = 0; i < s.nvattr && i < 10; i++) {
        const nvn_va_st a = attr(s, i);
        n += snprintf(line + n, sizeof line - n, " %x+%u/s%u", (unsigned)a.fmt, (unsigned)a.offset, (unsigned)a.stream);
    }
    for (int i = 0; i < 4; i++)
        if (s.vbuf[i].address)
            n += snprintf(line + n, sizeof line - n, " | vb%d %#llx+%#llx stride %u div %u", i, (unsigned long long)s.vbuf[i].address,
                          (unsigned long long)s.vbuf[i].size, s.vstream[i].stride, s.vstream[i].divisor);
    for (int u = 1; u <= 3; u++) {   // (the object block whole, the first words of the material's and the bones')
        const nvn_p_bind_buf& b = s.ubo[0][u];
        if (!b.addr) continue;
        float f[48] = {};
        const int words = u == 1 ? 48 : 16;
        ub_read(b.addr, f, std::min<uint64_t>(b.size, (uint64_t)words * 4));
        n += snprintf(line + n, sizeof line - n, " | c%d+%#llx [", u + 3, (unsigned long long)b.size);
        for (int k = 0; k < words && n < 1500; k++) n += snprintf(line + n, sizeof line - n, k ? " %.5g" : "%.5g", f[k]);
        n += snprintf(line + n, sizeof line - n, "]");
    }
    logf("%s", line);
}

// The static shadow map's whole set let go, its mesh draws' bottom levels and micromaps with it (another area's batch, or
// an area that has none)
void let_statics_go(State& S) {
    S.statics.clear(), S.static_keys.clear(), S.statics_gone.clear();
    inst::release_logged(inst::kStatic, "the static shadow map's set is let go (another area's batch, or none)");   // (ours, not #727's)
    inst::store().statics_stale = true;
    std::memset(S.static_left, 0, sizeof S.static_left), S.static_draws = S.static_mesh = 0, S.static_added = 0;
    for (const uint64_t key : S.static_mesh_keys) {
        const auto it = S.meshes.find(key);
        if (it == S.meshes.end()) continue;
        drop_blas(S, it->second.b);
        drop_micromap(S, it->second);
        S.meshes.erase(it);
    }
    S.static_mesh_keys.clear(), S.static_mesh_nth.clear(), S.pool_reset = true;
    S.static_mesh_asked = S.static_mesh_done = 0;
}

// Past a loading screen into an area that draws no static shadow map of its own (mask's Market walk, 11-16: the Market's
// 1586 casters, 1528 of them let go there by their streams' writes, the 58 others kept in a scene of 206 draws a frame
// that never drew a batch: the Market's geometry where that area stands, stray shadows), the area before's casters left.
// Another area loaded is known by its writes: a static noted before the gap let go since (gap_stale). A pause with no
// scene writes nothing and keeps the set; an area whose batch comes (during the loading screen or after) is past it
constexpr uint64_t kStaticWait = 30;   // (frames after the gap for a batch to start)
constexpr bool statics_orphaned(uint64_t frame, uint64_t gap_at, uint64_t gap_from, uint64_t static_frame, uint64_t gap_stale,
                                uint64_t statics) {
    return statics && gap_stale && static_frame <= gap_from && frame >= gap_at + kStaticWait;
}

/// (ours, not #727's) clothkeep=0|1, RX_VK_RT_CLOTH_KEEP=<frames> (default 3600, 0 off): how long a swaying draw's last captured shape stays a caster after the camera's passes stopped issuing it
uint64_t cloth_keep_frames() {
    static const uint64_t env = static_cast<uint64_t>(std::clamp(env_int("RX_VK_RT_CLOTH_KEEP", 3600), 0, 600000));
    return casters::clothkeep_word() == 0 ? 0 : env;
}

void begin_frame(State& S, uint64_t frame) {
    // (what the frame before drew too late for its own top level is this frame's to place)
    if (frame == S.frame + 1) S.carried = std::move(S.late);
    else S.carried.clear();
    // (frames with no scene between: a loading screen, another area, whose models stand at the same coordinates)
    if (frame != S.frame + 1)
        S.remembered.clear(), S.skin_notes.clear(), S.gap_from = S.scene_frame, S.gap_at = frame, S.gap_stale = 0;
    if (frame != S.frame + 1) S.lit_geos.clear(), S.plain_first.clear(), S.cut_objects.clear(), S.hull_geos.clear();   // (ours, not #727's: the hull rule's memory is an area's)
    if (frame != S.frame + 1) S.warp_frame = frame, S.warp_pending = true;   // (ours, not #727's: a loading screen is a warp, warp_free_pass)
    if (frame != S.frame + 1) inst::gap();   // (ours, not #727's: the remembered slots go, every row is written again)
    S.late.clear(), S.geos.clear(), S.late_geos.clear(), S.note_head.clear(), S.note_next.clear(), S.cam_block = 0, S.cascade_blocks.clear();
    S.mesh_draws.clear(), S.mesh_nth.clear(), S.mesh_arena_used = 0, S.mesh_pending = false, S.omm_arena_used = 0;
    S.xfb_used = 0;
    // (the falling leaves captured after the frame before's top level: this frame's to place. Their arena is written again
    // only after this frame's top level is recorded)
    if (frame == S.frame + 1) S.leaf_now = std::move(S.leaf_late);
    else S.leaf_now.clear();
    S.leaf_late.clear(), S.leaf_arena_used = 0;
    S.frame = frame;
    if ((frame & 15) == 0) S.st_note_frames++;
    S.notes.clear();
    S.depth = nullptr, S.area = 0, S.cam.valid = false;
    std::memset(S.reasons, 0, sizeof S.reasons);
    static const int log_at = env_int("RX_VK_RT_SCENE_LOG", getenv("RX_VK_RT_SCENE_SPV") ? 200 : -1);
    S.log_frame = (!S.log_done && log_at >= 0 && S.frames >= (uint64_t)log_at) || S.log_force;
    if (S.log_frame) S.lit_logged = 0;
}

// ---- diagnostics: the programs' SPIR-V ----------------------------------------------------------------------------------
void dump_spirv(std::unordered_set<uint64_t> keys) {
    const char* dir = getenv("RX_VK_RT_SCENE_SPV");
    if (!dir || keys.empty()) return;
    const std::string folder = dir;
    std::thread([keys = std::move(keys), folder] {
        std::mutex mu;
        std::unordered_set<uint64_t> done;
        program_cache_each([&](const KeptProgram& k) {
            if (!keys.count(k.key)) return;
            {
                std::lock_guard lk(mu);
                if (!done.insert(k.key).second) return;   // (one variant a program: their vertex stages are the same)
            }
            for (size_t i = 0; i < k.stages.size(); i++) {
                char path[600];
                snprintf(path, sizeof path, "%s/%016llx_%zu_%x.spv", folder.c_str(), (unsigned long long)k.key, i, (unsigned)k.stages[i].first);
                if (FILE* f = fopen(path, "wb")) fwrite(k.stages[i].second.data(), 4, k.stages[i].second.size(), f), fclose(f);
            }
        });
        logf("vk: rt scene: the SPIR-V of %zu of %zu programs written to %s", done.size(), keys.size(), folder.c_str());
    }).detach();
}

// ---- the debug picture --------------------------------------------------------------------------------------------------
int debug_mode_of(const char* v) {   // (0: none; 100: the top level built, no picture)
    return !strcmp(v, "tlas") ? 1 : !strcmp(v, "tlasn") ? 2 : !strcmp(v, "tlasd") ? 3 : !strcmp(v, "tlasi") ? 4 : !strcmp(v, "tlasf") ? 5
           : !strcmp(v, "tlasm") ? 6 : !strcmp(v, "tlasg") ? 7 : !strcmp(v, "tlasu") ? 8 : !strcmp(v, "tlass") ? 9 : !strcmp(v, "tlase") ? 11 : !strcmp(v, "build") ? 100 : hrec::mode_of(v);
}
int debug_mode() {
    static const int m = debug_mode_of(debug_view());
    const int now = st().debug_now.load(std::memory_order_relaxed);
    return now >= 0 ? now : m;
}
/// RX_VK_RT_DEBUG_FILE: "<view> [<mask>]" read again (every 30 presents)
void debug_file_read(State& S) {
    static const char* path = getenv("RX_VK_RT_DEBUG_FILE");
    if (!path) return;
    char line[64] = "";
    if (FILE* f = fopen(path, "r")) {
        if (!fgets(line, sizeof line, f)) line[0] = 0;
        fclose(f);
    } else {
        return;
    }
    char name[32] = "";
    unsigned mask = 0xff;
    int rule = -1;
    char own[8] = "";
    if (sscanf(line, "%31s %i %d %7s", name, (int*)&mask, &rule, own) < 1) return;
    if (!strcmp(name, "log")) {   // (the next frame's candidates logged, once; the view stays)
        if (!S.log_asked) S.log_asked = S.log_force = true;
        return;
    }
    S.log_asked = false;
    S.cutout_rule.store(rule, std::memory_order_relaxed);
    S.debug_shared_view.store(!strcmp(own, "view"), std::memory_order_relaxed);   // (a test: rt::view()'s camera, not the one read here)
    const int m = debug_mode_of(name);
    if (m != S.debug_now.load(std::memory_order_relaxed) || (mask & 0xff) != S.debug_mask.load(std::memory_order_relaxed))
        logf("vk: rt scene: the debug picture is now %s, mask %#x (RX_VK_RT_DEBUG_FILE)", m ? name : "off", mask & 0xff);
    S.debug_now.store(m, std::memory_order_relaxed), S.debug_mask.store(mask & 0xff, std::memory_order_relaxed);
}

bool make_debug(State& S) {
    if (S.debug_tried) return S.debug != VK_NULL_HANDLE;
    S.debug_tried = true;
    if (!dev.push_descriptor || !vkCmdPushDescriptorSetKHR) return false;
    const VkDescriptorSetLayoutBinding b[7] = {{0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                               {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},   // (5 and 6: rt::hit's table and bits,
                                               {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};  // with scene_alpha() only)
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    li.bindingCount = scene_alpha() ? 7 : 5, li.pBindings = b;
    VkDescriptorSetLayout set{};
    if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
    const VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1, pi.pSetLayouts = &set, pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &pr;
    if (vkCreatePipelineLayout(dev.device, &pi, nullptr, &S.debug_layout) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof RT_SCENE_DEBUG_COMP_SPV, mi.pCode = RT_SCENE_DEBUG_COMP_SPV;
    // (with the cuts and a hit's triangle: a module that declares their capabilities, which a device without them must not see)
    if (omm_ok && fetch_ok) mi.codeSize = sizeof RT_SCENE_DEBUG_FULL_COMP_SPV, mi.pCode = RT_SCENE_DEBUG_FULL_COMP_SPV;
    if (scene_alpha()) {   // (no micromaps and RX_VK_RT_ALPHA: the cut-outs' bits are tested in the rays)
        size_t words = 0;
        mi.pCode = hit::debug_shader(fetch_ok, &words), mi.codeSize = words * 4;
    }
    VkShaderModule m{};
    if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
    ci.layout = S.debug_layout;
    if (vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &S.debug) != VK_SUCCESS) S.debug = VK_NULL_HANDLE;
    vkDestroyShaderModule(dev.device, m, nullptr);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev.device, &si, nullptr, &S.point) != VK_SUCCESS) S.point = VK_NULL_HANDLE;
    void* map = nullptr;
    if (create_buffer(64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, S.counters, S.counters_memory, &map) && map) {
        S.counters_map = (uint32_t*)map;
        std::memset(map, 0, 64);
        flush_mapped(S.counters_memory, 64);
    }
    const bool ok = S.debug && S.point && S.counters_map;
    logf("vk: rt scene: the debug picture (RX_VK_RT_DEBUG=%s) %s", debug_view(), ok ? "ready" : "not made");
    if (!ok) S.debug = VK_NULL_HANDLE;
    return ok;
}

/// A view of one level and layer of a texture's image (the depth alone of a depth texture), made once an image
VkImageView view_of(State& S, const Texture* t, uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != S.views_gen) {   // (a texture was destroyed: its image's views may be stale)
        auto old = std::move(S.views);
        S.views.clear();
        later(S, [old] {
            for (const auto& kv : old) vkDestroyImageView(dev.device, kv.second, nullptr);
        });
        S.views_gen = gen;
    }
    const uint64_t key = mix(mix((uint64_t)(uintptr_t)t->image, level), layer);
    if (auto it = S.views.find(key); it != S.views.end()) return it->second;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = t->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = t->format;
    vc.subresourceRange = {(VkImageAspectFlags)(is_depth_format(t->format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), level, 1,
                           layer, 1};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(dev.device, &vc, nullptr, &v) != VK_SUCCESS) return VK_NULL_HANDLE;
    S.views[key] = v;
    return v;
}

void debug_counters_log(State& S) {
    if (!S.counters_map) return;
    invalidate_mapped(S.counters_memory, 64);
    uint32_t now[8], d[8];
    std::memcpy(now, S.counters_map, sizeof now);
    for (int i = 0; i < 8; i++) d[i] = now[i] - S.counters_last[i];   // (sums since the start, modulo 2^32: 120 frames of 4K stay under it)
    std::memcpy(S.counters_last, now, sizeof now);
    if (now[7] && now[7] - 1 < S.placed_now.size()) {   // (tlasu / tlass: what covers the point at the picture's (0.5, 0.85))
        const State::Placed& c = S.placed_now[now[7] - 1];
        logf("vk: rt scene: the hit or cover at the debug point is instance %u of %zu: program %016llx, %d indices, mask %#x, kind %c, "
             "matrix [%.3f %.3f %.3f %.2f | %.3f %.3f %.3f %.2f | %.3f %.3f %.3f %.2f]",
             now[7] - 1, S.placed_now.size(), (unsigned long long)c.program, c.count, c.mask, c.kind, c.m[0], c.m[1], c.m[2], c.m[3], c.m[4],
             c.m[5], c.m[6], c.m[7], c.m[8], c.m[9], c.m[10], c.m[11]);
    }
    if (!d[0]) return;
    const double all = d[0], drawn = (double)d[1] + d[2] + d[3] + d[4];
    logf("vk: rt scene: the top level against the scene's depth, %.1f M pixels: agree %.2f%%, the ray nearer %.2f%%, farther %.2f%%, "
         "nothing hit %.2f%%, a hit in the sky %.2f%%, sky in both %.2f%%; of the pixels the game drew, %.2f%% agree",
         all / 1e6, 100.0 * d[1] / all, 100.0 * d[2] / all, 100.0 * d[3] / all, 100.0 * d[4] / all, 100.0 * d[5] / all, 100.0 * d[6] / all,
         drawn > 0 ? 100.0 * d[1] / drawn : 0.0);
}

}  // namespace

hit::Region cut_bits(const Note& n, uint64_t frame, hit::Why* why = nullptr);   // (defined below, with the notes)
/// (ours, not #727's) A draw whose vertex stage moves the position by a sine of a uniform-fed value (the swaying banners, bunting and ropes: vk_rt_cloth.h finds them in the SPIR-V) is taken by transform feedback as the
/// particles are, each frame, so that its bottom level follows the game's own vertex stage; the view-projection is the vertex stage's own camera block's, as the mesh draws' (view: words 0 to 11, projection: 28 to 43 of
/// uniform block 0). It needs the capturing vertex stage made (scene_xfb_module): until then, and when the frame's budget is spent or the draw is far, the draw is left to the static note (its rest shape). True: taken
/// (ours, not #727's) hulls=0|1, RX_VK_RT_HULLS (default OFF: whether its facts match the game's draws is what the candidate lines tell)
bool hull_rule() {
    static const bool env = env_int("RX_VK_RT_HULLS", 0) != 0;
    const int word = casters::hulls_word();
    return word >= 0 ? word != 0 : env;
}

/// (ours, not #727's) A swaying draw's place: its program and its world translation to 1/8 m. The same banner has the same key whatever the order of the frame's draws, so its last capture is found again when it comes back, and a rest-shape copy is known to have a capture
uint64_t cloth_cell(uint64_t program, const Geo& g, const float* m) {
    static const bool env = env_int("RX_VK_RT_CLOTH_KEY", 1) != 0;
    const int word = casters::clothkey_word();
    return cloth_keep::place_of(program, cloth_keep::shape_of(g.ibuf, g.count, g.base_vertex, g.itype), m, word >= 0 ? word != 0 : env);   // (clothkey=1: the index stream's shape too; 0, the default: the place and the pass alone, as when the tent stood while drawn)
}

bool xfb_cloth_note(State& S, const NvnState& s, const Program& p, const DrawArgs& d, uint64_t frame, bool cascade, const Note& n) {
    const float* m = n.m;
    if (!xfb_ok || d.mesh || !d.indexed || d.indirect || d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES || d.count < 3 || d.instances != 1 || d.count > 3 * 40000) return false;
    // (the pre-pass's draws: each capture ends the scene's pass and opens it again; RX_VK_RT_CLOTH_PRE=0 leaves the pre-pass's copy of the cloth in its rest shape and takes the cascades' alone)
    static const bool pre_pass = env_int("RX_VK_RT_CLOTH_PRE", 1) != 0;
    if (!cascade && !pre_pass) return false;
    // (a cut-out is taken only where its cut goes with it: the baked bits, made for the rest shape's triangles, are the captured triangles' too (the capture writes the draw's corners in its index order, so triangle t is
    // the same card), and the instance is placed by the same place() as the rest shape's note, with its texture, alpha reference, fade, material and class. Where the cut is not bits (a device with micromaps), or its bits are not
    // made yet, or the game draws none of it, the draw is left to the rest shape's note: its leaves are better than a moving solid card)
    if (n.mask == kCutout) {
        const bool cut_known = scene_alpha() && n.c.format && n.c.format != kHoles && n.c.threshold < rt_fade::kHidden && !n.fade.hidden;
        if (!cut_known || !cut_bits(n, frame)) return cloth::fix_cut_refused(), false;
    }
    const Stage* vs = nullptr;
    for (const Stage& st : p.stages) {
        if (st.vk_stage & (VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT | VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT | VK_SHADER_STAGE_GEOMETRY_BIT)) return false;
        if (st.nvn_stage == 0) vs = &st;
    }
    if (!vs) return false;
    const nvn_p_bind_buf& block = s.ubo[0][0];
    float c[0xb0 / 4];
    if (!block.addr || block.size < sizeof c || !ub_read(block.addr, c, sizeof c)) return false;
    const float* proj = c + 0x70 / 4;
    const float view[16] = {c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], 0, 0, 0, 1};
    State::XfbPending x;
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            float sum = 0;
            for (int i = 0; i < 4; i++) sum += proj[r * 4 + i] * view[i * 4 + k];
            if (!std::isfinite(sum)) return false;
            x.vp[r * 4 + k] = sum;
        }
    float inv[16];
    if (!invert4(x.vp, inv) || !make_xfb(S)) return false;
    if (!scene_xfb_module(p)) return cloth::fix_not_ready(), false;   // (its capturing vertex stage is not made yet: the rest shape stands meanwhile)
    float dist2 = 0;
    if (S.cam.valid)
        for (int i = 0; i < 3; i++) dist2 += (m[i * 4 + 3] - S.cam.eye[i]) * (m[i * 4 + 3] - S.cam.eye[i]);
    if (cloth::admit(frame, std::sqrt(dist2), static_cast<uint32_t>(d.count) / 3) != 0) return false;
    const uint64_t pk = cloth_keep::mix(cloth_cell(p.key, n.g, m), cascade ? 0xfeedbacc1ull : 0xfeedbacc2ull);   // (the place and the pass: the key of its entry)
    x.on = true, x.pk = pk, x.prog = p.key, x.shape = cloth_keep::shape_of(n.g.ibuf, n.g.count, n.g.base_vertex, n.g.itype), x.corners = static_cast<uint32_t>(d.count) / 3 * 3, x.ccw = s.poly.front == NVN_FRONT_FACE_CCW;
    x.cloth = true, x.cloth_cascade = cascade, x.note = n;
    xfb_pending = x;
    xfb_wanted = true;
    cloth::fix_taken(static_cast<uint32_t>(d.count) / 3, cascade, n.mask == kCutout, p.key, p.variant);
    return true;
}

/// (longshot) Which of the scene's own buffers a device address is in (a device fault's report: the bottom levels' arena, the skinned and mesh arenas, the instances
/// and the rest); "" for none
std::string describe_scene_address(uint64_t address) {
    if (!address) return {};
    State& S = st();
    const struct { const char* name; uint64_t at, bytes; } buffers[] = {
        {"the bottom levels' arena", S.arena_address, S.arena_bytes},
        {"the mesh arena", S.mesh_arena_address, S.mesh_arena_bytes},
        {"the scene's pool", S.pool_address, S.pool_bytes},
        {"the transform-feedback arena", S.xfb_address, S.xfb_bytes},
        {"the leaf arena", S.leaf_arena_address, S.leaf_arena_bytes},
        {"the scratch", S.scratch_address, S.scratch_bytes},
        {"the cut-outs' arena", S.omm_arena_address, S.omm_arena_bytes},
        {"the cut-outs' scratch", S.omm_scratch_address, S.omm_scratch_bytes},
    };
    for (const auto& b : buffers)
        if (b.at && address >= b.at && address - b.at < b.bytes) {
            char text[96];
            std::snprintf(text, sizeof text, "%s (%#llx + %llu)", b.name, static_cast<unsigned long long>(b.at), static_cast<unsigned long long>(address - b.at));
            return text;
        }
    return {};
}

/// (longshot) What instance `index` of the top level was made from (vk_internal.h SceneInstance): false when it is not known (placed before the path mode's probe was on, or a number past the table)
bool describe_scene_instance(uint32_t index, SceneInstance* out) {   // (ours, not #727's)
    uint64_t program = 0, geometry = 0;
    uint32_t mask = 0, triangles = 0;
    char kind = 0;
    if (!glass::instance(index, &program, &geometry, &mask, &triangles, &kind)) return false;
    *out = SceneInstance{program, geometry, mask, triangles, kind};
    return true;
}

/// (longshot) What the casters' census kept of instance `index`: the source that placed it, its remembered age, its object block and the camera instances that share the block or the matrix; "" when nothing
std::string describe_scene_instance_sources(uint32_t index, bool brief) { return casters::describe(index, st().frame, brief); }

// ---- vk_main.cpp's hooks ------------------------------------------------------------------------------------------------
void scene_device_extensions(std::vector<const char*>& want, const std::vector<VkExtensionProperties>& all) {
    if (!on()) return;
    const char* const names[3] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                  VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    for (const char* name : names) {
        bool has = false;
        for (const auto& e : all) has |= !strcmp(e.extensionName, name);
        if (!has) {
            logf("vk: rt: RX_VK_RT=%d, but this device has no %s: no ray tracing", mode(), name);
            return;
        }
    }
    for (const char* name : names) {
        bool listed = false;
        for (const char* w : want) listed |= !strcmp(w, name);
        if (!listed) want.push_back(name);
    }
    asked = true;
    if (env_int("RX_VK_RT_OMM", 1) != 0)
        for (const auto& e : all)
            if (!strcmp(e.extensionName, VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME)) {
                want.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
                omm_asked = true;
                break;
            }
    // (asked for the cascades' capture, RX_VK_RT_XFB, or for the falling leaves', leaf_program)
    if (xfb_mode() != 0 || leaves_wanted())
        for (const auto& e : all)
            if (!strcmp(e.extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME)) {
                bool listed = false;
                for (const char* w : want) listed |= !strcmp(w, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
                if (!listed) want.push_back(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
                xfb_asked = true;
                break;
            }
    if (env_int("RX_VK_RT_FETCH", 1) != 0)
        for (const auto& e : all)
            if (!strcmp(e.extensionName, VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME)) {
                want.push_back(VK_KHR_RAY_TRACING_POSITION_FETCH_EXTENSION_NAME);
                fetch_asked = true;
                break;
            }
}

void scene_device_features(void**& tail) {
    if (!asked) return;
    *tail = &f_as, tail = &f_as.pNext;
    *tail = &f_rq, tail = &f_rq.pNext;
    if (omm_asked) *tail = &f_omm, tail = (void**)&f_omm.pNext;
    if (fetch_asked) *tail = &f_fetch, tail = (void**)&f_fetch.pNext;
    if (xfb_asked) *tail = &f_xfb, tail = (void**)&f_xfb.pNext;
}

void scene_device_features_checked() {
    if (!asked) return;
    // (only the builds on the device and the queries are used)
    f_as.accelerationStructureCaptureReplay = VK_FALSE;
    f_as.accelerationStructureIndirectBuild = VK_FALSE;
    f_as.accelerationStructureHostCommands = VK_FALSE;
    f_as.descriptorBindingAccelerationStructureUpdateAfterBind = VK_FALSE;
    f_omm.micromapCaptureReplay = VK_FALSE, f_omm.micromapHostCommands = VK_FALSE;
    f_xfb.geometryStreams = VK_FALSE;
}

void scene_device_made() {
    if (!asked) return;
#define RT_LOAD(var, name) var = (PFN_##name)vkGetDeviceProcAddr(dev.device, #name)
    RT_LOAD(as_create, vkCreateAccelerationStructureKHR);
    RT_LOAD(as_destroy, vkDestroyAccelerationStructureKHR);
    RT_LOAD(as_sizes, vkGetAccelerationStructureBuildSizesKHR);
    RT_LOAD(as_build, vkCmdBuildAccelerationStructuresKHR);
    RT_LOAD(as_address, vkGetAccelerationStructureDeviceAddressKHR);
    RT_LOAD(as_props, vkCmdWriteAccelerationStructuresPropertiesKHR);   // (ours, not #727's: not required: without them blascompact does nothing)
    RT_LOAD(as_copy, vkCmdCopyAccelerationStructureKHR);
    if (omm_asked && f_omm.micromap) {
        RT_LOAD(mm_create, vkCreateMicromapEXT);
        RT_LOAD(mm_destroy, vkDestroyMicromapEXT);
        RT_LOAD(mm_build, vkCmdBuildMicromapsEXT);
        RT_LOAD(mm_sizes, vkGetMicromapBuildSizesEXT);
        omm_ok = mm_create && mm_destroy && mm_build && mm_sizes;
    }
    fetch_ok = fetch_asked && f_fetch.rayTracingPositionFetch;
    if (xfb_asked && f_xfb.transformFeedback) {
        RT_LOAD(xfb_bind, vkCmdBindTransformFeedbackBuffersEXT);
        RT_LOAD(xfb_begin, vkCmdBeginTransformFeedbackEXT);
        RT_LOAD(xfb_end, vkCmdEndTransformFeedbackEXT);
        xfb_ok = xfb_bind && xfb_begin && xfb_end;
    }
#undef RT_LOAD
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &ap;
    vkGetPhysicalDeviceProperties2(dev.physical, &p2);
    scratch_align = std::max<uint32_t>(ap.minAccelerationStructureScratchOffsetAlignment, 16);
    bool ok = f_as.accelerationStructure && f_rq.rayQuery && dev.vk12.bufferDeviceAddress && as_create && as_destroy && as_sizes && as_build &&
              as_address;
    // (the game's memory pools are imported host memory, and bottom levels are built from them in place: whether the driver
    // takes the build-input usage on such a buffer is asked once, with no memory behind it)
    if (ok && dev.external_memory_host) {
        VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        eb.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.pNext = &eb;
        bi.size = 1 << 20;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                   VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                   VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        VkBuffer probe = VK_NULL_HANDLE;
        const VkResult r = vkCreateBuffer(dev.device, &bi, nullptr, &probe);
        if (r != VK_SUCCESS) {
            logf("vk: rt: the driver refuses acceleration structure build inputs in imported host memory (VkResult %d): no ray tracing", (int)r);
            ok = false;
        } else {
            vkDestroyBuffer(dev.device, probe, nullptr);
        }
    }
    traces.store(ok, std::memory_order_relaxed);
    logf("vk: rt: RX_VK_RT=%d%s%s: acceleration structures %d, ray queries %d (%u instances, %llu triangles a geometry at most, scratch "
         "aligned to %u): %s",
         mode(), *debug_view() ? ", RX_VK_RT_DEBUG=" : "", debug_view(), (int)f_as.accelerationStructure, (int)f_rq.rayQuery,
         (unsigned)ap.maxInstanceCount, (unsigned long long)ap.maxPrimitiveCount, scratch_align,
         ok ? "the scene is kept as acceleration structures" : "no ray tracing on this device");
    if (ok) logf("vk: rt: opacity micromaps (VK_EXT_opacity_micromap) %s", omm_ok ? "on: the cards are cut in the structure" : "not there or off");
}

bool scene_supported() { return traces.load(std::memory_order_relaxed); }
bool scene_position_fetch() { return scene_supported() && fetch_ok; }
bool scene_cuts() { return scene_supported() && omm_ok; }
bool scene_alpha() { return scene_supported() && !omm_ok && dev.null_descriptor && dev.push_descriptor && hit::wanted(); }


VkBuffer scene_materials(VkDeviceSize* bytes) {
    if (bytes) *bytes = (VkDeviceSize)kMaterials * 32;
    return st().materials;
}

VkBufferUsageFlags scene_buffer_usage() {
    return scene_supported() ? VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR : 0;
}

// ---- the frame's draws --------------------------------------------------------------------------------------------------

namespace {
thread_local SceneDrawFacts t_facts;   // (ours, not #727's: scene_last_draw)
}  // namespace

SceneDrawFacts scene_last_draw(uint64_t program) {
    SceneDrawFacts f = t_facts;
    if (!f.known || f.program != program) return SceneDrawFacts{};
    if (f.geometry) f.instance = scene_instance_class(f.geometry);
    return f;
}

uint8_t scene_instance_class(uint64_t geometry) {
    State& S = st();
    std::lock_guard lk(S.mu);
    return S.geos.count(geometry) ? 1 : S.late_geos.count(geometry) ? 2 : 0;
}

uint64_t scene_geometry_hash(const NvnState& s, const DrawArgs& d) {
    if (d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES || d.count < 3 || d.instances != 1 || (d.itype != 1 && d.itype != 2) || s.nvattr < 1) return 0;
    const nvn_va_st pos = attr(s, 0);
    if (pos.fmt != NVN_FORMAT_RGB32F && pos.fmt != NVN_FORMAT_RGBA16F) return 0;
    const bool half = pos.fmt == NVN_FORMAT_RGBA16F;
    const uint32_t stream = pos.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address, vsize = s.vbuf[stream].size;
    if (!vbuf || !stride || stride % unit || pos.offset % unit || vbuf % unit || s.vstream[stream].divisor || vsize < stride || d.base_vertex < 0 || !d.ibuf || d.ibuf % (static_cast<uint64_t>(1) << d.itype)) return 0;
    Geo g;
    g.vbuf = vbuf, g.vsize = vsize, g.ibuf = d.ibuf, g.stride = stride, g.pos = pos.offset;
    g.count = d.count - d.count % 3, g.base_vertex = d.base_vertex, g.itype = static_cast<uint8_t>(d.itype), g.half = half;
    return GeoHash{}(g);
}

void scene_note_draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at) {
    if (!scene_supported()) return;
    t_facts = SceneDrawFacts{}, t_facts.known = true, t_facts.program = p.key, t_facts.geometry = scene_geometry_hash(s, d), t_facts.dw = s.ds.dw != 0, t_facts.blended = (s.color.blend_en & 1) != 0;   // (ours, not #727's: what the intake does with this draw, scene_last_draw)
    if (emitters::measure_wanted() && !(at.n >= 1 && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32 && at.depth && at.depth_format == VK_FORMAT_D32_SFLOAT)) emitters::draw_offscreen(s, p, d, skinned(s) >= 0, at.width, at.height, static_cast<uint32_t>(at.n >= 1 ? at.color_format[0] : 0));   // (ours, not #727's: a named flame drawn into a particle layer)
    // (the scene's depth pre-pass and whatever else writes its depth: the forward lighting's draws test it and leave it)
    if (!at.depth || !s.ds.dt || s.raster_discard) return emitters::note_not_scene(p, !at.depth ? "the draw has no depth target" : !s.ds.dt ? "no depth test: the sky dome, a screen effect or the interface" : "raster discard");   // (ours, not #727's: the emission census says why a draw never came to the emitters' look)
    const bool color = at.n >= 1 && at.color[0] && at.color_format[0] == VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    const bool d32 = at.depth_format == VK_FORMAT_D32_SFLOAT;
    const bool scene = color && d32;
    if (!scene) emitters::note_not_scene(p, "target is not the scene's colour and depth (a shadow map, a particle layer, the interface): the offscreen route's, flames=1");   // (ours, not #727's)
    // (the forward lighting's draws write the scene's colour: their textures say what the geometry's material is. They write
    // the depth again too, equal to the pre-pass's: the same geometry at the same place, in the top level once)
    // (any draw into the scene's colour is asked: the channel mask did not tell the lighting's draws from the pre-pass's, and
    // with the mask part running most of the lighting's were not asked at all; a draw whose fragment stage has no textures
    // answers at once)
    const bool lit = scene;
    t_facts.scene = scene, t_facts.lit = lit;
    if (scene && emit::on()) cost::timed(cost::kEmit, [&] { emit::draw(s, p, d, at); });   // (the timed: ours, not #727's)   // (RX_VK_RT_EMIT_CENSUS: the emission census, vk_rt_emit.cpp)
    if (scene && emitters::wanted()) cost::timed(cost::kEmitters, [&] { emitters::draw(s, p, d, skinned(s) >= 0); });   // (a lantern's bulb is a light of ours: vk_rt_emitters.cpp)
    if (!s.ds.dw && !lit) return;
    static const bool cascades = env_int("RX_VK_RT_CASCADES", 1) != 0;
    const bool cascade = !scene && cascades && at.n == 0 && at.depth_format == VK_FORMAT_D16_UNORM;   // (one of the sun's)
    t_facts.cascade = cascade;
    // (the depth-only draws into targets of 4096 and more, counted for the log: the game's static sun shadow map is 12288 x
    // 12288. Whether its draws are among the cascades' (D16) or apart, and how often they come)
    if (at.n == 0 && (at.width >= 4096 || at.depth->width >= 4096) && s.ds.dw) {
        static std::atomic<uint64_t> big[4], frames{0}, last_frame{0}, first_frame{0};
        const int k = at.depth_format == VK_FORMAT_D16_UNORM ? 0 : at.depth_format == VK_FORMAT_D32_SFLOAT ? 1 : 2;
        const uint64_t f = texture_frame_no();
        big[k]++;
        if (last_frame.exchange(f) != f) frames++;
        if (!first_frame.load()) first_frame = f;
        static std::atomic<uint64_t> next{0};
        if (f >= next.load()) {
            next = f + 120;
            logf("vk: rt scene: depth-only draws into large targets so far: %llu D16, %llu D32F, %llu other, in %llu frames (the first %llu, "
                 "now %llu); this one: texture #%u %ux%u, the pass %ux%u, format %u, viewport %.0f %.0f %.0f %.0f, program %016llx%s, %d indices x %d",
                 (unsigned long long)big[0].load(), (unsigned long long)big[1].load(), (unsigned long long)big[2].load(),
                 (unsigned long long)frames.load(), (unsigned long long)first_frame.load(), (unsigned long long)f, at.depth->id,
                 at.depth->width, at.depth->height, at.width, at.height, (unsigned)at.depth_format, s.viewport[0][0], s.viewport[0][1],
                 s.viewport[0][2], s.viewport[0][3], (unsigned long long)p.key, d.mesh ? " (mesh)" : "", d.count, d.instances);
        }
    }
    if (!scene && !cascade) return;
    {   // (RX_VK_RT_LEAF_LOG=<key>,...: a test, each draw of those programs said, 200 at most, whatever is done with it)
        static const std::unordered_set<uint64_t> leaf_log = [] {
            std::unordered_set<uint64_t> k;
            if (const char* e = getenv("RX_VK_RT_LEAF_LOG"))
                for (const char* q = e; *q;) {
                    char* end;
                    const uint64_t v = strtoull(q, &end, 16);
                    if (end == q) break;
                    k.insert(v), q = *end ? end + 1 : end;
                }
            return k;
        }();
        static std::atomic<int> told{0};
        if (!leaf_log.empty() && leaf_log.count(p.key) && told++ < 200) {
            logf("vk: rt scene: leaf log: frame %llu %s dt %d dw %d blend %d, %ux%u", (unsigned long long)texture_frame_no(),
                 scene ? "scene" : "cascade", (int)s.ds.dt, (int)s.ds.dw, (int)(s.color.blend_en & 1), at.width, at.height);
            log_candidate(s, p, d, R_TAKEN);
        }
    }
    State& S = st();
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    if (S.frame != frame) begin_frame(S, frame);
    if (scene) S.scene_frame = frame;
    if (scene && emitters::wanted()) flame_sprite_note(S, s, p);   // (ours, not #727's: the flip-book flame's sprites' emission jobs)
    // (the notes' own CPU time, for the status line: one frame in sixteen is timed, with the replay's cheap clock)
    struct NoteTimed {
        State& S;
        int64_t t0;
        ~NoteTimed() {
            if (t0) S.st_note_ns += prof_now() - t0;
        }
    } note_timed{S, (frame & 15) == 0 ? prof_now() : 0};
    const uint64_t area = (uint64_t)at.width * at.height;
    // (another target of the scene's size is not the scene, even drawn with its camera: the depth-only layer the game draws
    // after the light mask holds flat sheets over the paths that the scene's own depth never gets; taken, rays stopped on them)
    const bool layer = false;
    // (RX_VK_RT_STATIC_MAP=0: the static shadow map's draws are not taken)
    static const bool static_maps = env_int("RX_VK_RT_STATIC_MAP", 1) != 0;
    const bool static_map = cascade && at.depth->width >= 8192;
    if (static_map && !static_maps) return;
    const bool built = !static_map && S.tlas_frame == frame;   // (this frame's top level is made: what writes depth now is carried to the next)
    // (a static caster once: by its geometry, its place and, a terrain patch, what places its vertices)
    const auto keep_static = [&](const Note& x) {
        uint64_t h = GeoHash{}(x.g);
        for (int i = 0; i < 12; i++) h = mix(h, (uint64_t)(int64_t)std::llround((double)x.m[i] * 1024.0));
        if (x.terrain) {
            uint32_t w[sizeof(TerrainPush) / 4];
            std::memcpy(w, &x.t, sizeof w);
            for (uint32_t v : w) h = mix(h, v);
            h = mix(h, x.tex);
        }
        if (S.statics.size() < 30000 && S.static_keys.insert(h).second) {
            S.statics.push_back(x), S.static_added++;
            S.statics.back().checked = true, S.statics.back().noted = memory_generation(), S.statics.back().noted_frame = frame;
        }
    };
    // (what is blended over the scene is not the solid world, though it writes depth: the water's surface (6aec94b96e0e8953),
    // drawn after the lighting, would be carried as a lid over what lies under it)
    const bool blended = scene && (s.color.blend_en & 1) != 0;
    // (ours, not #727's: glassintake=0|1, RX_VK_RT_GLASS_INTAKE (default on): a window program's lit draw (a flat pane whose colour depends on the view, the glass of the Temple of Time's windows) writes no depth and is blended or not: it was a draw for its material only, and the glass was an
    // instance only where its depth pre-pass draw was taken. Now the lit draw is an ordinary camera instance when the pre-pass has none of that geometry this frame, carried to the next frame when the top level is already built, and keeps the camera's class)
    static const bool pane_env = env_int("RX_VK_RT_GLASS_INTAKE", 0) != 0;
    const int pane_word = casters::glassintake_word();
    const bool pane = scene && !cascade && s.ds.dt && !s.ds.dw && (pane_word >= 0 ? pane_word != 0 : pane_env) && glass::is_window(p.key);
    const bool late = built && !cascade && ((s.ds.dw && !blended) || pane);
    const bool solid = (s.ds.dw && !blended && (!built || late)) || pane;
    t_facts.solid = solid, t_facts.late = late;
    // (a falling leaf: captured by transform feedback for the sun's rays alone, leaf_note)
    if (scene && !cascade && area == S.area && S.area && leaf_program(p.key)) return void(leaf_note(S, s, p, d, frame));
    // (a draw into another target of the scene's size is asked for its material only: with the mask part running the
    // lighting's draws did not have the pre-pass's depth texture, and none of them was asked)
    bool material_only = false;
    if (!solid) {
        if (!lit || area != S.area) return;
        material_only = true;
    } else if (static_map) {
        // (the static shadow map's draws come while the area loads, thousands in a frame or two and no scene yet: the area's
        // whole static world as the sun sees it, what the camera never shows and no cascade reaches (a mound's shade by
        // Link's house, a cliff's across Kakariko's terraces). Kept until another area's batch.
        // A batch after a pause is another area's only past a loading screen (gap_from: the last scene before frames with
        // none, after the batch before). Without one it is the same area's map drawn again in part (the Market: 1572 casters,
        // then 3, 3 and 33 at a time; Kakariko: 1830, then 289): its casters join the set (static_keys: the same caster
        // once), and its mesh draws are not captured again (their keys are counted, not their geometry: twice in the pool).
        // Past 30000 casters the set starts again as before
        // (decided again at each batch's first draw, an empty set included: a new area's batch after a set let go whole by its
        // streams' writes is no part)
        if (frame > S.static_frame + 30)
            S.static_merge = !S.statics.empty() && S.gap_from <= S.static_frame && S.statics.size() < 25000;
        if (frame > S.static_frame + 30 && S.static_merge) {
            static std::atomic<int> told{0};
            if (told++ < 24)
                logf("vk: rt scene: the static shadow map is drawn again in part (no loading screen since): its casters join the "
                     "%zu kept", S.statics.size());
            std::memset(S.static_left, 0, sizeof S.static_left), S.static_draws = S.static_mesh = 0, S.static_added = 0;
        } else if (frame > S.static_frame + 30 && (!S.statics.empty() || !S.static_mesh_keys.empty())) {
            logf("vk: rt scene: the static shadow map is drawn again: %zu casters of the area before let go", S.statics.size());
            let_statics_go(S);
        }
        S.static_frame = frame;
        S.static_draws++;
    } else if (cascade) {
        if (!S.area || built) return;   // (no scene yet this frame: a cascade of nothing we trace)
    } else if (built) {
        if (at.depth != S.depth) {
            if (!lit || area != S.area) return;
            material_only = true;
        }
    } else if (!layer) {
        // (a smaller view: a reflection, a model's portrait. And nothing under 320 x 180 is a scene at all: the game draws a
        // 128 x 128 environment probe before the scene, some frames, with cameras of its own. Taken for the frame's first
        // "scene", its mesh draws were captured and, the notes cleared when the real scene began, stayed: geometry by the
        // wrong camera, in no view, that stood between the ground and the sun (program 6ea0c171f1a7b6d8, found with tlass))
        if (area < S.area || area < 320 * 180 || !camera_of(S, s, at)) return;
        if (area > S.area || at.depth != S.depth) {
            if (area == S.area) return;   // (another target of the scene's size: the first one with a camera is the scene)
            S.notes.clear(), S.geos.clear(), S.note_head.clear(), S.note_next.clear();
            S.mesh_draws.clear(), S.mesh_nth.clear(), S.mesh_arena_used = 0, S.omm_arena_used = 0, S.mesh_pending = false;
            S.xfb_used = 0;
            std::memset(S.reasons, 0, sizeof S.reasons);
            S.area = area, S.depth = at.depth, S.depth_level = at.depth_level, S.depth_layer = at.depth_layer, S.cam = S.cam_read;
            S.cam_block = s.ubo[0][0].addr;
        }
    }
    const auto leave = [&](Reason why) {
        t_facts.reason = static_cast<uint8_t>(why);
        // (a caster of a cascade with a vertex rule not known here: by transform feedback, when its stage is of the family)
        if (static_map) return void(S.static_left[why]++);   // (not counted with the cascades': a batch of thousands, once an area)
        if (cascade && solid && !material_only && !late && (why == R_INSTANCED || why == R_FORMAT || why == R_LAYOUT) &&
            xfb_note(S, s, p, d, frame))
            return;
        if (cascade && why != R_TAKEN && solid && !material_only) {   // (a caster the sun's rays will not meet: counted apart)
            S.st_cascade_left[why]++;
            if (S.log_frame) S.spv_keys.insert(p.key);   // (RX_VK_RT_SCENE_SPV: its stages written out, to read its rule)
            if (S.cascade_left_keys.size() < 24 && S.cascade_left_keys.insert(p.key).second)
                logf("vk: rt scene: a draw of a sun cascade is left out, next line:"), log_candidate(s, p, d, why);
        }
        if (!solid || material_only || (cascade && why != R_TAKEN)) return;   // (counted by reason once, in the pre-pass)
        if (late) {   // (not counted: said in a logged frame)
            if (S.log_frame) logf("vk: rt scene log: late, next line:"), log_candidate(s, p, d, why);
            return;
        }
        S.reasons[why]++;
        if (S.log_frame) log_candidate(s, p, d, why), S.spv_keys.insert(p.key);
    };
    if (d.mesh && static_map && !p.fallback) S.static_mesh++;   // (counted once: the capture's own pass is the fallback's)
    if (d.mesh) {
        if (big::wanted()) big::drew(p.key, p.key, rt_big::pass_of(static_map, cascade, material_only, late), (s.color.blend_en & 1) != 0, s.ds.dw, s.ds.dt, static_cast<uint32_t>(d.count), true);   // (ours, not #727's: vk_rt_scene_big.h)
        // (RX_VK_RT_MESH_TEST: what that program's draws are, said forty times)
        static const uint64_t test_key = getenv("RX_VK_RT_MESH_TEST") ? strtoull(getenv("RX_VK_RT_MESH_TEST"), nullptr, 16) : 0;
        static std::atomic<int> told{0};
        if (test_key && p.key == test_key && told++ < 40)
            logf("vk: rt scene: mesh test %016llx: frame %llu, %ux%u colour %d depth %d, the scene's depth %d, built %d late %d solid %d "
                 "material only %d cascade %d blended %d depth write %d test %d, fallback %d, ubo[0][0] %#llx ubo[7][0] %#llx ubo[6][0] %#llx, the "
                 "scene's camera block %#llx, instances %d count %d",
                 (unsigned long long)p.key, (unsigned long long)frame, at.width, at.height, (int)at.color_format[0], (int)at.depth_format,
                 at.depth == S.depth, built, late, solid, material_only, cascade, blended, (int)s.ds.dw, (int)s.ds.dt, (int)p.fallback,
                 (unsigned long long)s.ubo[0][0].addr, (unsigned long long)s.ubo[7][0].addr, (unsigned long long)s.ubo[6][0].addr,
                 (unsigned long long)S.cam_block, d.instances, d.count);
        // (through the compute fallback its records can be read once it is recorded: scene_after_draw)
        static const bool meshes = env_int("RX_VK_RT_MESH", 1) != 0;
        // (and by the scene's own camera: the block its pre-pass's first draw had)
        // (a cascade's mesh draws are the foliage and the trunks as the sun sees them, whatever the camera's culling leaves
        // of them: taken as kCascade. RX_VK_RT_CASCADE_MESH=0: not taken)
        // (RX_VK_RT_CASCADE_MESH=2, 3, 4...: a test, only the frame's first, second, third... cascade's)
        static const int cascade_meshes = env_int("RX_VK_RT_CASCADE_MESH", 1);
        // (the camera block is the mesh stage's own: the vertex stage's binding is what the last draw with a vertex stage left,
        // in a cascade the cascade before's, and by it the cascades' foliage stood in the air before the camera)
        const uint64_t block = s.ubo[7][0].addr ? s.ubo[7][0].addr : s.ubo[0][0].addr;
        // (natively drawn, RX_VK_RT_NATIVE_MESH=0: not taken): its triangles through its compute fallback, run for them alone
        // after the draw (vk_draw.cpp) on the frames its bottom level is built again; kept from before on the others
        static const bool native_meshes = env_int("RX_VK_RT_NATIVE_MESH", 1) != 0;
        bool take = meshes && (p.fallback || native_meshes) && solid && !late && !material_only;
        if (take && static_map) {
            // (one of the static shadow map's: captured once, for the area: capture_static_mesh. RX_VK_RT_STATIC_MESH=0: not)
            static const bool static_meshes = env_int("RX_VK_RT_STATIC_MESH", 1) != 0;
            take = static_meshes && block != 0 && !S.static_merge;   // (a part drawn again: its mesh draws are in the pool already)
        } else if (take && cascade) {
            size_t which = 0;
            while (which < S.cascade_blocks.size() && S.cascade_blocks[which] != block) which++;
            if (which == S.cascade_blocks.size()) S.cascade_blocks.push_back(block);
            take = cascade_meshes != 0 && block != 0 && (cascade_meshes == 1 || (size_t)(cascade_meshes - 2) == which);
            if (S.log_frame)
                logf("vk: rt scene log: cascade mesh %016llx: cascade %zu, block %#llx (vertex stage's %#llx)", (unsigned long long)p.key, which,
                     (unsigned long long)block, (unsigned long long)s.ubo[0][0].addr);
        } else if (take) {
            take = block == S.cam_block;
        }
        if (take && !p.fallback && static_map) {   // (natively drawn: its fallback run for the capture, this once)
            native_wanted = true, S.native_pk = mix(p.key, 0x57a71c57ull), S.native_pending = true;
            S.static_mesh_asked++;
            return;
        }
        if (take && !p.fallback) {
            const uint64_t pk = cascade ? mix(p.key, 0xca5cadeull) : p.key;
            const auto it = S.meshes.find(mix(pk, S.mesh_nth[pk]));
            if (it != S.meshes.end() && it->second.slot && mesh_kept(S, it->second, frame)) {
                const MeshEntry& e = it->second;
                MeshDraw kept{mix(pk, S.mesh_nth[pk]++), 0, e.cap, e.cards, 0, true};
                S.mesh_draws.push_back(kept);
                S.st_mesh_kept++;
                return;
            }
            native_wanted = true, S.native_pk = pk, S.native_pending = true;
            S.st_native_asked++;
            return;
        }
        if (take) {
            S.mesh_cascade = cascade, S.mesh_block = block, S.mesh_static = static_map;
            // (a card, as the game's foliage programs have them: the mesh stage's last three lines one generic's x, y and z
            // (the texture coordinates and the layer), and an array texture in the fragment stage, its first the alpha's)
            // (or, the large leaves: its last two lines a generic's x and y, and a fragment stage that discards with no
            // texture at all, by a shape of the coordinates against the material block's threshold: rt_scene_omm.comp's SHAPE)
            S.mesh_pending = true, S.mesh_uv = 0, S.mesh_tex = 0, S.mesh_shape = false, S.mesh_threshold = 0.5f;
            S.mesh_ccw = s.poly.front == NVN_FRONT_FACE_CCW;
            bool two = false, bare = false;
            for (const Stage& st : p.stages) {
                if (st.nvn_stage == 7) {
                    uint32_t lines = 0, last[3] = {0, 0, 0};
                    for (uint32_t a = 0; a < 512; a++)
                        if (st.info.stores.mask[a]) last[0] = last[1], last[1] = last[2], last[2] = a, lines++;
                    if (lines >= 7 && last[0] >= 32 && (last[0] - 32) % 4 == 0 && last[1] == last[0] + 1 && last[2] == last[0] + 2)
                        S.mesh_uv = 1 + lines - 3;
                    else if (lines >= 6 && last[1] >= 32 && (last[1] - 32) % 4 == 0 && last[2] == last[1] + 1)
                        S.mesh_uv = 1 + lines - 2, two = true;
                } else if (st.nvn_stage == 1 && st.info.uses_demote_to_helper_invocation) {
                    const Shader::TextureDescriptor* td = nullptr;
                    for (const auto& t : st.info.texture_descriptors)
                        if (t.type == Shader::TextureType::ColorArray2D && (!td || t.cbuf_offset < td->cbuf_offset)) td = &t;
                    if (td) S.mesh_tex = stage_cbuf_word(s, st, td->cbuf_index, td->cbuf_offset);
                    bare = st.info.texture_descriptors.empty();
                    if (bare && (st.info.constant_buffer_mask & (1u << 5)) && st.info.constant_buffer_used_sizes[5] >= 0x1b4) {
                        const uint32_t w = stage_cbuf_word(s, st, 5, 0x1b0);
                        float f;
                        std::memcpy(&f, &w, 4);
                        if (f > 0.0f && f <= 1.0f) S.mesh_threshold = f;
                    }
                }
            }
            S.mesh_shape = two && bare;
            if (census::on()) census::note(s, p, {census::kMesh, cascade ? (S.mesh_uv ? 0x88u : 0x80u) : S.mesh_uv ? kFoliage : kOpaque, false, cascade, {}, 0, S.mesh_uv, S.mesh_tex});
            if (two && !bare) S.mesh_uv = 0;   // (two coordinates and a texture: not a layout known here)
            return;
        }
        return leave(R_MESH);
    }
    if (d.indirect) return leave(R_INDIRECT);
    if (!d.indexed) return leave(R_ARRAYS);
    // (what the game draws with an alpha test: its coverage is its alpha, or its fragment stage discards by a 2D texture it
    // samples. A discard alone is not one: the solid world's programs discard too, to fade a model in or out by a pattern.
    // RX_VK_RT_CUTOUT=0: alpha to coverage alone; 2: any discard)
    static const int cutout_env = env_int("RX_VK_RT_CUTOUT", 1);
    const int cutout_rule = S.cutout_rule.load(std::memory_order_relaxed) >= 0 ? S.cutout_rule.load(std::memory_order_relaxed) : cutout_env;
    bool cutout = s.ms.a2c != 0;
    for (const Stage& st : p.stages) {
        if (st.nvn_stage != 1 || !st.info.uses_demote_to_helper_invocation || cutout_rule == 0) continue;
        if (cutout_rule >= 2) cutout = true;
        for (const auto& td : st.info.texture_descriptors)
            if (td.type == Shader::TextureType::Color2D) cutout = true;
    }
    if (cascade && !cutout && scene_alpha())   // (ours, not #727's: a caster that discards by something we do not read stays whole: counted, vk_rt_hit.h)
        for (const Stage& st : p.stages)
            if (st.nvn_stage == 1 && st.info.uses_demote_to_helper_invocation) hit::note_unread_discard();
    const bool ccw = s.poly.front == NVN_FRONT_FACE_CCW;
    if (d.prim == NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP) {   // (the height field ground)
        Note t;
        if (S.notes.size() >= 32768 || !terrain_note(s, p, d, t)) return leave(R_PRIM);
        if (big::wanted()) big::drew(GeoHash{}(t.g), p.key, rt_big::pass_of(static_map, cascade, material_only, late), (s.color.blend_en & 1) != 0, s.ds.dw, s.ds.dt, static_cast<uint32_t>(d.count), false);   // (ours, not #727's)
        if (lit) material_note(S, s, p, t.g, true);
        if (census::on()) for (const Stage& st : p.stages) if (st.nvn_stage == 1) census::note(s, p, {census::kTerrain, kOpaque, lit, cascade, {}, ground_map(s, st)});
        if (!solid || late || material_only) return;   // (the ground is in the pre-pass)
        t.mask = kOpaque, t.ccw = ccw, t.cascade = cascade;   // (the ground is solid, whatever its fragment stage fades)
        holes_note(s, p, t.c);
        for (const Stage& st : p.stages)
            if (st.nvn_stage == 1) {
                t.ground = ground_map(s, st);
                if (!lit) ground_material(S, s, st);   // (its record, once the array is known: by the map alone)
            }
        if (static_map) keep_static(t);
        else S.notes.push_back(t);
        return leave(R_TAKEN);
    }
    if (d.prim != NVN_DRAW_PRIMITIVE_TRIANGLES || d.count < 3) return leave(R_PRIM);
    if (d.instances != 1) return leave(R_INSTANCED);
    if (d.itype != 1 && d.itype != 2) return leave(R_INDEX8);
    if (s.nvattr < 1) return leave(R_FORMAT);
    const nvn_va_st pos = attr(s, 0);
    if (pos.fmt != NVN_FORMAT_RGB32F && pos.fmt != NVN_FORMAT_RGBA16F) return leave(R_FORMAT);
    const bool half = pos.fmt == NVN_FORMAT_RGBA16F;
    const uint32_t stream = pos.stream & 15, stride = s.vstream[stream].stride, unit = half ? 2 : 4;
    const uint64_t vbuf = s.vbuf[stream].address, vsize = s.vbuf[stream].size;
    if (!vbuf || !stride || stride % unit || pos.offset % unit || vbuf % unit || s.vstream[stream].divisor || vsize < stride ||
        d.base_vertex < 0 || !d.ibuf || d.ibuf % ((uint64_t)1 << d.itype) || S.notes.size() >= 32768)
        return leave(R_LAYOUT);
    Note n;
    n.g.vbuf = vbuf, n.g.vsize = vsize, n.g.ibuf = d.ibuf, n.g.stride = stride, n.g.pos = pos.offset;
    n.g.count = d.count - d.count % 3, n.g.base_vertex = d.base_vertex, n.g.itype = (uint8_t)d.itype, n.g.half = half;
    n.object = s.ubo[0][1].addr;
    if (big::wanted()) big::drew(GeoHash{}(n.g), p.key, rt_big::pass_of(static_map, cascade, material_only, late), (s.color.blend_en & 1) != 0, s.ds.dw, s.ds.dt, static_cast<uint32_t>(d.count), false);   // (ours, not #727's: what drew this geometry, vk_rt_scene_big.h)
    if (lit) cost::timed(cost::kMaterial, [&] { material_note(S, s, p, n.g); });
    bool plain = false;   // (ours, not #727's: hulls)
    if (scene && !cascade) {
        const Stage* fs = nullptr;
        for (const Stage& st : p.stages)
            if (st.nvn_stage == 1) fs = &st;
        plain = fs && fs->info.texture_descriptors.empty() && !fs->info.uses_demote_to_helper_invocation && !cutout && fs->info.loads.mask.none() && fs->info.constant_buffer_mask == 0;   // (a constant output: no texture, no discard, no attribute and no constant buffer read: a flat-coloured lit program reads colours, a pre-pass's does not)
        if (scene && !cascade && !plain) {
            if (S.lit_geos.size() < 400000) S.lit_geos.insert(GeoHash{}(n.g));
        }
        if (cutout && n.object && S.cut_objects.size() < 200000) S.cut_objects.insert(n.object);
    }
    if (lit && cutout && !cascade && skinned(s) < 0) {   // (ours, not #727's: preupgrade=0|1, RX_VK_RT_PRE_UPGRADE (default on): a lit draw that cuts out gives its cut to the notes of its geometry the pre-pass made as solid (its program has no texture: 2da3572d6933bfd1 draws a constant)
        static const bool upgrade_env = env_int("RX_VK_RT_PRE_UPGRADE", 0) != 0;
        const int upgrade_word = casters::preupgrade_word();
        if (upgrade_word >= 0 ? upgrade_word != 0 : upgrade_env) {
            const auto at_gh = S.note_head.find(GeoHash{}(n.g));
            bool any = false;
            if (at_gh != S.note_head.end())
                for (uint32_t i = at_gh->second; i != ~0u && i < S.notes.size(); i = S.note_next[i]) {
                    Note& t = S.notes[i];
                    if (t.mask != kOpaque || t.skinned || t.terrain || t.cascade || t.program == p.key) continue;
                    t.mask = kCutout, cut_note(s, p, t.c), any = true, S.st_upgraded++, S.tot_upgraded++;
                }
            if (!any) (at_gh == S.note_head.end() ? S.st_upgrade_misses : S.st_upgrade_already)++;   // (no note of that geometry at all / its notes are cut-outs already or of another kind)
        }
    }
    if (census::on()) census::note(s, p, {skinned(s) >= 0 ? census::kSkinned : census::kStatic, cutout ? kCutout : skinned(s) >= 0 ? kSkinned : kOpaque, lit, cascade, census::colour_of(S.geo_material, S.slot_mean, GeoHash{}(n.g))});
    if (!solid || material_only) return;
    const uint64_t gh = GeoHash{}(n.g);
    if (pane) {   // (the pre-pass took this geometry this frame: its instance stands, the lit draw's material is told already; else this draw is the instance)
        if (S.geos.count(gh)) return void(S.st_pane_had++), void(S.tot_pane_had++);
        S.st_pane++, S.tot_pane++, S.st_pane_late += late, S.tot_pane_late += late;
        n.pane = true;
    }
    if (late) {
        if (S.geos.count(gh) || S.late.size() >= 4096) return;   // (in this frame's already: the lighting's draw of it)
        S.late_geos.insert(gh);   // (ours, not #727's: a late instance of this geometry is made: scene_instance_class)
    } else if (!cascade) {
        S.geos.insert(gh);
    }
    if (const int palette = skinned(s); palette >= 0) {
        // (in a cascade the same character is drawn again with a palette and an origin of that pass's own: it would be in the
        // top level twice. The ones the camera sees are enough: the game gives the characters shadow maps of their own)
        if (cascade) return;
        if (stride % 4 || pos.offset % 4 || vbuf % 4 || !skin_layout(s, palette, n.k)) return leave(R_SKINNED);
        n.skinned = true;
    }
    // (the object block: its matrix, 3 x 4, and at 0x40 the origin the vertex stage adds after it. A skinned draw's vertices
    // are placed by its bones and that origin, the matrix not read)
    const nvn_p_bind_buf& object = s.ubo[0][1];
    float block[19];
    if (!object.addr || object.size < sizeof block || !ub_read(object.addr, block, sizeof block)) return leave(R_BLOCK);
    for (float f : block)
        if (!std::isfinite(f)) return leave(R_BLOCK);
    static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    std::memcpy(n.m, n.skinned ? identity : block, sizeof n.m);
    if (n.skinned) {
        // (the influences the vertex stage takes of a vertex, the block's word at 0x30: 6 for Link's tunic, 7 for his skin,
        // whose layout has room for 8 and whose eighth weight and joint are not weights: skinned with it, his arms and legs
        // were flung out of the picture)
        uint32_t influences;
        std::memcpy(&influences, &block[12], 4);
        if (influences >= 1 && influences <= 8) n.k.formats |= influences << 16;
    }
    n.m[3] += block[16], n.m[7] += block[17], n.m[11] += block[18];
    n.program = p.key;
    n.mask = cutout ? kCutout : n.skinned ? kSkinned : kOpaque, n.ccw = ccw, n.cascade = cascade, n.plain = plain, n.cmask = static_cast<uint8_t>(s.chmask.mask & 0xF);
    if (cloth::on() && !n.skinned) {   // (ours, not #727's: RX_VK_RT_CLOTH_PROBE, a draw taken as a static model: what its vertex stage and attributes say of it)
        cloth::DrawFacts facts;
        facts.key = p.key, facts.variant = p.variant, facts.triangles = static_cast<uint32_t>(n.g.count) / 3, facts.pass = static_map ? 2 : cascade ? 1 : 0, facts.nvattr = static_cast<uint32_t>(s.nvattr);
        for (int i = 1; i < s.nvattr && facts.int_attr < 0; i++) {
            const uint32_t f = attr(s, i).fmt;
            if (f == NVN_FORMAT_RGBA16UI || f == NVN_FORMAT_RGBA8UI || f == NVN_FORMAT_R8UI || f == NVN_FORMAT_R16UI || f == NVN_FORMAT_RG8UI) facts.int_attr = i, facts.int_fmt = f;
        }
        for (const int slot : {3, 4})
            if (facts.bone_block < 0 && s.ubo[0][slot].addr && s.ubo[0][slot].size >= 48 && s.ubo[0][slot].size % 48 == 0) facts.bone_block = slot;
        cloth::note_draw(facts);
    }
    int cloth_class = 0;
    if (!n.skinned && !late && cloth::fix_on() && !p.fallback && !p.mesh) cost::timed(cost::kClothFlag, [&] { cloth_class = cloth::flagged(p.key, p.variant); });
    if (cloth_class == 1) {   // (ours, not #727's: the swaying cloth, xfb_cloth_note)
        S.cloth_keys.insert(p.key);
        // (a static shadow map draw of the swaying cloth, drawn once while the area loads with the wind of that moment, is kept as its rest shape, ours, not #727's: a tent or banner out of both the camera's and the cascades' view has no capture and no other copy. It is not placed where a capture stands at its place)
    }
    if (cutout && (!n.skinned || skinned_bits())) cut_note(s, p, n.c);
    if (cutout && !n.skinned && !cascade && !static_map && !late)   // (ours, not #727's: the discard's terms beyond the alpha, read from the program's SPIR-V: only with fadeout=1 or a scene probe)
        n.fade = fadeout::note(s, p, GeoHash{}(n.g), {n.g.vbuf, n.g.vsize, n.g.ibuf, n.g.stride, n.g.pos, n.g.count, n.g.base_vertex, n.g.itype, n.g.half}, n.m);
    if (hrec::wanted()) n.tex_uv = hrec::uv_of(s);
    if (!n.skinned && !late && !static_map && S.cloth_keys.count(p.key) && cloth::fix_on() && [&] { bool ok = false; cost::timed(cost::kCloth, [&] { ok = xfb_cloth_note(S, s, p, d, frame, cascade, n); }); return ok; }()) return leave(R_TAKEN);   // (ours, not #727's: the swaying cloth, with the note it would have had)
    if (late) {
        // (a skinned one's palette as it is now: the game may write that memory again before the next frame's top level)
        if (n.skinned) {
            n.palette.resize((size_t)n.k.nbones * 48);
            if (!ub_read(n.k.bones, n.palette.data(), n.palette.size())) return;
        }
        n.late = true;
        n.checked = true, n.noted = memory_generation(), n.noted_frame = frame;
        S.late.push_back(std::move(n));
        return leave(R_TAKEN);
    }
    if (static_map) keep_static(n);
    else {
        if (!cascade) {   // (ours, not #727's: preupgrade: a chain by geometry, no allocation a note)
            const uint32_t idx = static_cast<uint32_t>(S.notes.size());
            S.note_next.resize(idx + 1, ~0u);
            const auto head = S.note_head.find(GeoHash{}(n.g));
            if (head != S.note_head.end()) S.note_next[idx] = head->second, head->second = idx;
            else S.note_head.emplace(GeoHash{}(n.g), idx);
        }
        S.notes.push_back(std::move(n));
    }
    leave(R_TAKEN);
}

// ---- the top level ------------------------------------------------------------------------------------------------------
/// An alpha-tested model's bits for the rays, where the device has no micromaps (vk_rt_hit.h): none for any other draw
hit::Region cut_bits(const Note& n, uint64_t frame, hit::Why* why) {
    if (why) *why = hit::Why::kNone;   // (a draw that is not a cut-out needs none)
    if (n.mask != kCutout || !scene_alpha()) return {};
    if (why) *why = n.skinned && !skinned_bits() ? hit::Why::kSkinned : hit::Why::kNotInFamily;
    if (!n.c.format || n.c.format == kHoles || (n.skinned && !skinned_bits()) || n.terrain) return {};
    if (n.c.threshold >= rt_fade::kHidden) return {};   // (ours, not #727's: the game draws none of it, the instance is taken by no ray: place() below; nothing is baked for it)
    hit::Source s;
    s.geometry = GeoHash{}(n.g), s.vbuf = n.g.vbuf, s.vsize = n.g.vsize, s.ibuf = n.g.ibuf, s.count = n.g.count, s.base_vertex = n.g.base_vertex;
    s.itype = n.g.itype, s.cbuf = n.c.buf, s.csize = n.c.size, s.cstride = n.c.stride, s.coffset = n.c.offset, s.cformat = n.c.format;
    s.ctexture = n.c.tex, s.threshold = n.c.threshold, s.skinned = n.skinned;
    std::memcpy(s.m, n.c.m, sizeof s.m);
    return hit::cut(s, frame, why);
}

/// (ours, not #727's) blascompact=0|1, RX_VK_RT_BLAS_COMPACT (default OFF): the functions are there, and the word or the variable says so
bool compact_wanted(State& S) {
    (void)S;
    static const bool env = env_int("RX_VK_RT_BLAS_COMPACT", 0) != 0;
    const int word = casters::blascompact_word();
    return as_props && as_copy && (word >= 0 ? word != 0 : env);
}

/// (ours, not #727's) One frame of the compaction, recorded after the frame's builds and before the top level: the sizes that came back are read (without waiting), the sizes of the structures built long enough ago are asked for,
/// the copies of those smaller by enough are recorded, and the copies that have run are swapped in (their rows written again next frame, the old structure destroyed on the deferred list). Every Vulkan call is the extension's own:
/// a query pool of VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR (the accelerationStructure feature), the property written by vkCmdWriteAccelerationStructuresPropertiesKHR, a destination made as a bottom level of the queried
/// size in a buffer with the acceleration structure storage usage, and vkCmdCopyAccelerationStructureKHR in COMPACT mode from a source built with ALLOW_COMPACTION
void compact_step(State& S, VkCommandBuffer cmd, uint64_t frame) {
    blas_compact::Compactor& c = S.compactor;
    c.set_enabled(compact_wanted(S), frame);
    if (!c.enabled() && c.pending() == 0) return;
    if (!S.compact_pool) {
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
        qi.queryCount = c.limits.slots;
        if (vkCreateQueryPool(dev.device, &qi, nullptr, &S.compact_pool) != VK_SUCCESS) {
            S.compact_pool = VK_NULL_HANDLE;
            c.set_enabled(false, frame);
            return;
        }
    }
    for (const auto& [id, slot] : c.asked()) {   // (the sizes that came back: read without waiting; an answer not there is not an error)
        uint64_t data[2] = {0, 0};
        const VkResult r = vkGetQueryPoolResults(dev.device, S.compact_pool, slot, 1, sizeof data, data, sizeof data, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        const bool available = r == VK_SUCCESS && data[1] != 0;
        c.result(id, available, available ? data[0] : 0, frame);
    }
    for (const auto& [id, size] : c.to_copy()) {   // (the copies)
        const auto bi = S.compact_blas.find(id);
        State::CompactDest d;
        if (bi == S.compact_blas.end() || !bi->second->as || !make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, size, d.as, d.buffer, d.memory, &d.address)) {
            c.copy_recorded(id, false, frame);
            continue;
        }
        d.bytes = size;
        VkCopyAccelerationStructureInfoKHR ci{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR};
        ci.src = bi->second->as, ci.dst = d.as, ci.mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR;
        ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (recorded into cmd itself, as the builds are)
        full_barrier(cmd, "barrier (rt scene: before a bottom level is compacted)");
        as_copy(cmd, &ci);
        full_barrier(cmd, "barrier (rt scene: a bottom level compacted)");
        note_work();
        S.compact_dest[id] = d;
        c.copy_recorded(id, true, frame);
    }
    const auto asks = c.to_query(frame);
    if (!asks.empty()) {   // (the sizes of the structures built long enough ago: asked, the answers read in the next frames)
        ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);
        full_barrier(cmd, "barrier (rt scene: before the compacted sizes are asked)");
        for (const auto& [id, slot] : asks) {
            const auto bi = S.compact_blas.find(id);
            if (bi == S.compact_blas.end() || !bi->second->as) {
                c.dropped(id, frame);
                continue;
            }
            (::vkx::vkCmdResetQueryPool)(cmd, S.compact_pool, slot, 1);   // (direct, not through the recorder: the write below follows it in cmd)
            const VkAccelerationStructureKHR as = bi->second->as;
            as_props(cmd, 1, &as, VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, S.compact_pool, slot);
        }
        note_work();
    }
    for (const uint64_t id : c.to_swap(frame)) {   // (the copies that have run: swapped in)
        const auto bi = S.compact_blas.find(id);
        const auto di = S.compact_dest.find(id);
        if (bi == S.compact_blas.end() || di == S.compact_dest.end()) {
            c.dropped(id, frame);
            continue;
        }
        Blas& b = *bi->second;
        const State::CompactDest d = di->second;
        S.compact_dest.erase(di);
        c.swapped(id, frame);
        const VkAccelerationStructureKHR old_as = b.as;
        const VkBuffer old_buffer = b.buffer;
        const VmaAllocation old_memory = b.memory;
        later(S, [old_as, old_buffer, old_memory] {   // (the old structure: its address is in rows that are written again next frame, and in the top levels of the frames in flight)
            as_destroy(dev.device, old_as, nullptr);
            destroy_buffer(old_buffer, old_memory);
        });
        S.blas_bytes = S.blas_bytes - std::min(S.blas_bytes, b.bytes) + d.bytes;
        b.as = d.as, b.buffer = d.buffer, b.memory = d.memory, b.address = d.address, b.bytes = d.bytes, b.compacted = true;
        inst::store().bottom_changed(&b, false);   // (ours, not #727's: the compacted structure's address: its rows are written again)
    }
}

#include "vk_rt_scene_inst.inc"   // (ours, not #727's: the instance store's check, which needs this file's types)

VkAccelerationStructureKHR scene_tlas(VkCommandBuffer cmd) {
    if (!scene_supported()) return VK_NULL_HANDLE;
    State& S = st();
    std::lock_guard lk(S.mu);
    const uint64_t frame = texture_frame_no();
    if (S.tlas_frame == frame) return S.tlas_ok ? S.tlas : VK_NULL_HANDLE;
    if (S.frame != frame || S.notes.empty()) return VK_NULL_HANDLE;   // (nothing noted yet: a later call of the frame may have it)
    S.tlas_frame = frame, S.tlas_ok = false;
    big::frame(S.cam.eye, S.cam.valid);   // (ours, not #727's: the frame's list of the biggest instances starts again)
    fade::tick();
    fadeout::tick();   // (ours, not #727's: the line of the cut-outs' alpha references, every 600 frames)
    // (ours, not #727's: the instance store, RX_VK_RT_PERSIST. What lists instances by their number in the array keeps it off)
    inst::frame_begin(frame, big::active() ? "RX_VK_RT_SCENE_BIG, _LEAVE or _WHO is on, or the control file has a leave rule or sun probes (they list instances by number)"   // (ours, not #727's)
                             : debug_mode() ? "RX_VK_RT_DEBUG is on (its picture names instances by number)"
                                            : nullptr);
    const bool persist = inst::active(), persist_check = inst::checking();
    const uint32_t inst_base = inst::stable();
    inst::Store& T = inst::store();
    // (ours, not #727's: RX_VK_RT_CASTER_CENSUS=1: one frame in 600 has every kept caster looked at again (each stored row written), so that the census sees them all; casters::note says what place() makes)
    casters::set_status(pt_on());
    {   // (ours, not #727's: the path-traced mode announces itself to the emitters, so that a flame beside one of the game's lamps is kept as an emitter: set when the state changes, every frame it is looked at)
        static int announced = -1;
        if (announced != (pt_on() ? 1 : 0)) announced = pt_on() ? 1 : 0, emitters::set_path_mode(pt_on());
    }
    const bool kept_changed = casters::poll(S.presents);   // (the live words keptclass= and keepall=: RX_VK_RT_PT_CTL)
    if (kept_changed && persist) T.make_all_urgent();      // (the kept class changes the masks of the stored rows)
    if (const int keepall = casters::take_keepall(); keepall >= 0) preload_mark(S, keepall != 0);
    if (temple::frame(S.cam.eye, S.cam.valid, pt_on(), S.presents)) preload_mark(S, true);   // (ours, not #727's: inside a building the models seen are kept as the area's: roofkeep=, vk_rt_temple.h)
    const bool path_mode = pt_on();
    if (!S.cloth_keys.empty() && !cloth::fix_on()) S.cloth_keys.clear();   // (ours, not #727's: the swaying cloth's capture is off now: its kept copies are placed again)
    const bool census_frame = casters::begin(S.presents);
    if (census_frame && persist) T.make_all_urgent();
    int census_src = -3;   // (what place() is placing: -1 the camera's draw, a casters::Source, -3 not counted: carried, late, skinned, terrain)
    if (glass::poll() && persist) T.make_all_urgent();   // (ours, not #727's: the glass's rule for instance masks changed: the stored rows are written again at their next look)
    uint32_t put_slot = inst::kNoSlot;   // (the instance place() writes goes to this slot, not after the frame's)
    bool probe_store = false;            // (near_first of a candidate for a slot also looks at the stored instances)
    if (inst::was_reset()) {             // (the store was let go: the slots its notes name are not its now)
        for (Note& x : S.statics) x.inst = 0;
        T.pending.clear(), T.dormant.clear();
        for (auto& kv : S.remembered) {
            kv.second.inst = 0;
            if (persist) T.pending.push_back(kv.first);
        }
    }
    std::vector<std::pair<uint64_t, inst::Near>> own_now;   // (RX_VK_RT_PERSIST=check: the frame's own placed instances)
    if (scene_alpha()) hit::begin(frame);
    if (hrec::wanted()) hrec::begin(frame);
    const auto t0 = std::chrono::steady_clock::now();
    struct Timed {
        State& S;
        std::chrono::steady_clock::time_point t0;
        ~Timed() { S.st_ns += (std::chrono::steady_clock::now() - t0).count(); }
    } timed{S, t0};
    const bool cost_on = cost::on();   // (ours, not #727's: RX_VK_RT_COST)
    const cost::TotalSpan cost_total(S.cost.total, cost_on);
    if (cost_on) S.cost.frames++;
    end_pass(cmd);
    GprofSpan gp(cmd, "rt scene: bottom levels built, the top level");

    static const uint64_t scratch_want = (uint64_t)std::clamp(env_int("RX_VK_RT_SCRATCH_MB", dev.mesh_shader ? 64 : 192), 8, 1024) << 20;
    static const uint64_t tris_a_frame = (uint64_t)std::max(env_int("RX_VK_RT_BUILD_TRIS", 400000), 1000);
    if (!S.scratch) {
        if (!create_device_buffer(scratch_want, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, S.scratch,
                                  S.scratch_memory, true))
            return S.scratch = VK_NULL_HANDLE, VK_NULL_HANDLE;
        S.scratch_address = address_of(S.scratch), S.scratch_bytes = scratch_want;
    }

    // (the bottom levels: found, or made and built within the frame's budget; an instance for each draw whose one is built)
    struct Build {
        Blas* b;
        bool cards = false;   // (an opacity micromap over it)
        bool compactable = false;   // (ours, not #727's: built with ALLOW_COMPACTION)
        VkMicromapUsageEXT usage;
        VkAccelerationStructureTrianglesOpacityMicromapEXT omm;
        VkAccelerationStructureGeometryKHR geo;
        VkAccelerationStructureBuildGeometryInfoKHR info;
        VkAccelerationStructureBuildRangeInfoKHR range;
    };
    std::vector<Build> builds;
    std::vector<VkAccelerationStructureInstanceKHR> instances;
    S.placed_now.clear();
    instances.reserve(S.notes.size());
    std::unordered_set<uint64_t> placed;   // (a geometry at a place once: the pre-pass and a later pass may both draw it)
    // (and once within 2 cm: the exact hash above splits a cascade's copy from the camera's when their rounding falls on two
    // sides of a step. The rotation and scale to 1/256, the place in 2 cm cells, the 27 cells around looked at)
    // (kept: an instance not drawn this frame (of the static shadow map, remembered). It is also left out where the same
    // geometry stands within 2 cm with a rotation less than 0.05 apart: a card the wind turns (0.002 to 0.024 at the Kokiri
    // spawn, 30 a frame) was placed twice, as captured while the area loaded and as drawn now. Crossed cards of one geometry
    // stay apart. The frame's own draws come first)
    std::unordered_set<uint64_t> placed_near;
    std::unordered_multimap<uint64_t, std::array<float, 9>> placed_loose;
    static const bool near_dedupe = env_int("RX_VK_RT_NEAR_DEDUPE", 1) != 0;   // (0: the exact hash alone)
    const auto near_first = [&](const Geo& g, const float* m, bool kept = false) {
        if (!near_dedupe) return true;
        const cost::Span cost_near(S.cost.search, cost_on);   // (ours, not #727's)
        if (cost_on) S.cost.near_calls++, S.cost.near_kept += kept;
        const uint64_t gh = GeoHash{}(g);
        if (probe_store && T.near_dup(inst::near_of(gh, m))) return false;   // (ours, not #727's: a stored instance is within the test)
        uint64_t h = gh ^ 0x6e3aull;
        for (int i : {0, 1, 2, 4, 5, 6, 8, 9, 10}) h = mix(h, (uint64_t)(int64_t)std::llround((double)m[i] * 256.0));
        int64_t c[3];
        for (int i = 0; i < 3; i++) c[i] = (int64_t)std::floor((double)m[i * 4 + 3] / 0.02);
        const auto key = [&](uint64_t k, int64_t x, int64_t y, int64_t z) { return mix(mix(mix(k, (uint64_t)x), (uint64_t)y), (uint64_t)z); };
        const uint64_t loose = gh ^ 0x51c7ull;
        for (int dx = -1; dx <= 1; dx++)
            for (int dy = -1; dy <= 1; dy++)
                for (int dz = -1; dz <= 1; dz++) {
                    if (placed_near.count(key(h, c[0] + dx, c[1] + dy, c[2] + dz))) return false;
                    if (!kept) continue;
                    const auto range = placed_loose.equal_range(key(loose, c[0] + dx, c[1] + dy, c[2] + dz));
                    for (auto it = range.first; it != range.second; ++it) {
                        float d = 0;
                        for (int i = 0; i < 9; i++) d = std::max(d, std::fabs(it->second[i] - m[i + i / 3]));
                        if (d < 0.05f) return false;
                    }
                }
        placed_near.insert(key(h, c[0], c[1], c[2]));
        std::array<float, 9> r;
        for (int i = 0; i < 9; i++) r[i] = m[i + i / 3];
        placed_loose.emplace(key(loose, c[0], c[1], c[2]), r);
        return true;
    };
    static const bool remember = env_int("RX_VK_RT_REMEMBER", 1) != 0;
    const uint32_t gen = memory_generation();
    uint64_t scratch_used = 0, tris = 0, waiting = 0, arena_used = 0, skin_tris = 0, terrain_tris = 0, omm_scratch_used = 0;
    std::vector<VkMicromapBuildInfoEXT> micromaps;
    std::vector<VkMicromapUsageEXT> micromap_usage;
    std::vector<SkinPush> skin_jobs;
    std::vector<TerrainJob> terrain_jobs;
    std::unordered_map<uint64_t, uint32_t> nth;   // (the same model drawn twice with other bones: the n-th draw of it keeps its own bottom level)
    std::vector<CutJob> cut_jobs;
    const bool swap_on = [] {   // (default OFF since the all-in build's run: it let go hundreds of buildings' copies an interval; keptswap=1 and RX_VK_RT_KEPT_SWAP=1 turn it on, keptgone=0 turns it off)
        static const bool env = getenv("RX_VK_RT_KEPT_SWAP") && atoi(getenv("RX_VK_RT_KEPT_SWAP")) != 0;
        const int word = casters::keptswap_word();
        if (word >= 0) return word != 0;
        if (casters::keptgone_word() == 0) return false;
        return env;
    }();
    // (ours, not #727's: keptswap=1, the default when the rule is on: a copy is not let go for a coarser level of detail, one with under RX_VK_RT_KEPT_SWAP_MIN_PCT (50) per cent of its triangles: the far tree's 46-triangle card would be the only shadow
    // of the 860-triangle one's place. keptswap=2 takes any replacer, as the probe's 160 lines did)
    const bool swap_any = casters::keptswap_word() == 2;
    static const int swap_min_pct = std::clamp(env_int("RX_VK_RT_KEPT_SWAP_MIN_PCT", 50), 0, 100);
    // (ours, not #727's: RX_VK_RT_KEPT_SWAP_PROBE=1, default off: the rule is evaluated and, for each copy it WOULD let go, the copy and what stands where it stood are logged; nothing is let go unless the rule is on)
    const bool swap_probe = [] { static const bool p = getenv("RX_VK_RT_KEPT_SWAP_PROBE") && atoi(getenv("RX_VK_RT_KEPT_SWAP_PROBE")) != 0; return p; }();
    const bool swap_eval = swap_on || swap_probe;
    std::vector<kept_swap::Entry> drawn_now;   // (ours, not #727's: the geometries the camera's pre-pass drew this frame, with spheres)
    std::vector<float> casc_dists;   // (ours, not #727's: the distances of this frame's cascade notes from the camera: how far the cascades draw)
    // (kept_gen: not 0 for an instance not drawn this frame (remembered, of the static shadow map, carried, a skinned object
    // out of view); the logged frame names it)
    int64_t cost_age = -1;   // (ours, not #727's: the frames since the camera drew the kept model place() is called for, RX_VK_RT_COST)
    const auto place = [&](const Note& n, const float* m, uint64_t reference, bool cut = false, bool shown = false, uint32_t kept_gen = 0,
                           const hit::Region& alpha = {}, hit::Why why = hit::Why::kNone) {
        const cost::Span cost_place(S.cost.place, cost_on);   // (ours, not #727's)
        VkAccelerationStructureInstanceKHR in{};
        std::memcpy(in.transform.matrix, m, 48);
        const auto material = S.geo_material.find(GeoHash{}(n.g));
        const auto tinted = n.object ? S.object_material.find(mix(GeoHash{}(n.g), n.object)) : S.object_material.end();
        in.instanceCustomIndex = tinted != S.object_material.end() ? tinted->second : material != S.geo_material.end() ? material->second.slot : 0;
        if (n.terrain) {   // (a terrain patch: its map's material)
            const auto g = S.ground_slot.find(n.ground);
            in.instanceCustomIndex = n.ground && g != S.ground_slot.end() ? g->second : 0;
        }
        // (what the game draws over the lit scene with depth, carried from the frame before, is its own kind unless it is a
        // character: sheets over the paths and the like, which a sun or AO ray must not stop on)
        in.mask = n.late && n.mask == kOpaque && !n.pane ? static_cast<uint8_t>(kLate) : n.cascade && n.mask != kCutout ? static_cast<uint8_t>(kBlocker) : n.mask;
        // (a cascade's draw of what the scene's pre-pass has drawn before is a thing of the world out of view now: a caster a
        // reflection may show. What only the cascades ever draw is the game's shadow blocker, to no eye)
        // (ours, not #727's: in the path-traced mode with keptclass=1 a remembered model and a static shadow map caster of the camera's own geometry keep the camera's class, rt_kept_policy.h)
        if (in.mask == kBlocker && shown) in.mask = kept::caster_mask(n.mask, true, path_mode, casters::keptclass() || temple::keptclass(), census_src == static_cast<int>(casters::kRemembered) || census_src == static_cast<int>(casters::kStaticMap));
        // (RX_VK_RT_TERRAIN_MASK=<mask>, a test: the height-field ground under a mask of its own, to see it apart)
        static const int terrain_mask = env_int("RX_VK_RT_TERRAIN_MASK", 0);
        if (terrain_mask && n.terrain) in.mask = (uint8_t)terrain_mask;
        if (n.mask == kCutout && n.c.format && n.c.format != kHoles && n.c.threshold >= rt_fade::kHidden) in.mask = 0;   // (ours, not #727's: a cut-out the game draws nothing of, its reference past every alpha: taken by no ray, the way glass is below)
        if (n.mask == kCutout && n.fade.hidden) in.mask = 0;   // (ours, not #727's: a cut-out the game's program discards the most of, fadeout=1: taken by no ray, rt_fade_rule.h)
        if (path_mode && (census_src == -1 || census_src == static_cast<int>(casters::kRemembered)) && !n.skinned && !n.terrain && (n.mask == kOpaque || n.mask == kCutout) && n.g.count >= 900)   // (ours, not #727's: a model of the camera's, its box for the estimate of being inside a building: vk_rt_temple.h)
            temple::note_model(GeoHash{}(n.g), {n.g.vbuf, n.g.vsize, n.g.ibuf, n.g.stride, n.g.pos, n.g.count, n.g.base_vertex, n.g.itype, n.g.half}, m);
        if (glass::passes(n.program)) in.mask = 0;   // (ours, not #727's: the glass of a window under glasspass=all is taken by no ray: the sun and the sky come in)
        // THE SUN THROUGH A CONFIRMED OPENING (ours, not #727's: the emitters' sunpass=1, rt_sunpass.h, docs/ray-tracing.md): an instance of an opening's object block that stands in the opening's footprint (its pre-pass twin, its frame: not a door of the
        // same block, which stands elsewhere) has the pass mask 0x20, which the sun's, the sky's, the lights' and the eye's rays leave out; the pane drops the sun's part of its far-face term, so the sun is counted once. The rows are written again when the set changes
        if (n.object && !n.skinned && !n.terrain && emitters::sun_pass_active()) {
            float lo[3], hi[3];
            if (big::world_box(GeoHash{}(n.g), {n.g.vbuf, n.g.vsize, n.g.ibuf, n.g.stride, n.g.pos, n.g.count, n.g.base_vertex, n.g.itype, n.g.half}, m, lo, hi) && emitters::sun_passes_box(n.object, lo, hi)) in.mask = rt_sunpass::kPassMask, emitters::note_sun_instance();   // (ours, not #727's: the sun through a confirmed opening)
        }
        if (big::active()) {   // (ours, not #727's: the biggest instances told, the leave list: vk_rt_scene_big.h)
            big::Placed bp;
            bp.key = GeoHash{}(n.g), bp.program = n.program, bp.mask = in.mask, bp.tris = static_cast<uint32_t>(n.g.count) / 3;
            bp.has_geom = true, bp.g = {n.g.vbuf, n.g.vsize, n.g.ibuf, n.g.stride, n.g.pos, n.g.count, n.g.base_vertex, n.g.itype, n.g.half};
            std::memcpy(bp.m, m, sizeof bp.m);
            bp.terrain = n.terrain, bp.skinned = n.skinned, bp.cascade = n.cascade, bp.late = n.late, bp.shown = shown, bp.kept = kept_gen != 0;
            if (n.c.format && n.c.format != kHoles) bp.cut_tex = n.c.tex & 0xFFFFF, bp.thr_raw = n.c.thr_raw, bp.thr_used = n.c.threshold;   // (ours, not #727's: the cut's facts for the probes' line)
            bp.age = cost_age;
            bp.fade_share = n.fade.share, bp.fade_near = n.fade.at_nearest, bp.fade_far = n.fade.at_farthest, bp.fade_words = n.fade.words, bp.fade_hidden = n.fade.hidden;
            const big::Verdict verdict = big::place(bp);
            if (verdict == big::Verdict::kLeft) return;
        }

        // (an instance with baked bits is not opaque: the rays that test them are offered its triangles, vk_rt_hit.h)
        if (in.mask == kBlocker && scene_alpha()) hit::note_blocker();   // (ours, not #727's: counted for the status line; the sun's rays from near receivers leave the class out by their mask)
        in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                   (alpha ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR) |
                   (n.ccw ? 0 : VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR);
        in.accelerationStructureReference = reference;
        uint32_t row = inst_base + static_cast<uint32_t>(instances.size());   // (ours, not #727's: the instance's number: a kept one's slot, or after the store's rows)
        if (put_slot != inst::kNoSlot) {
            inst::Bytes bytes;
            std::memcpy(bytes.b.data(), &in, 64);
            T.put(put_slot, bytes, static_cast<bool>(alpha), n.mask == kCutout ? 1 : n.mask == kSkinned ? 2 : 0);
            row = put_slot;
        } else {
            instances.push_back(in);
        }
        const cost::Span cost_hooks(S.cost.hooks, cost_on);   // (ours, not #727's: to the end of the lambda's hooks)
        if (cost_on) {
            S.cost.placed++;
            if (kept_gen && kept_gen != UINT32_MAX) cost::kept(S.cost, in.mask, m, S.cam.eye, cost_age);
        }
        hit::place(row, alpha);
        hit::tally(in.mask, alpha, why);
        glass::note_mask(in.mask);   // (ours, not #727's: what the path mode's ray mask leaves out, counted)
        if (glass::collecting()) glass::note_placed({n.program, GeoHash{}(n.g), static_cast<uint32_t>(n.g.count) / 3, in.mask, n.mask, n.skinned, n.terrain, n.cascade, n.late, shown});   // (ours, not #727's: the glass census and the trial)
        if (casters::wanted() && census_src != -3 && !n.skinned && !n.terrain) {   // (ours, not #727's: the census and the probe's account of what the instance was made from)
            casters::Item item;
            item.object = n.object, item.geometry = GeoHash{}(n.g), item.tris = static_cast<uint32_t>(n.g.count) / 3, item.mask = in.mask, item.program = n.program;
            std::memcpy(item.m, m, sizeof item.m);
            casters::note(row, census_src, item, cost_age >= 0 ? frame - static_cast<uint64_t>(cost_age) : 0, shown);
        }
        if (glass::probing()) glass::note_instance(row, n.program, GeoHash{}(n.g), in.mask, static_cast<uint32_t>(n.g.count) / 3, n.skinned ? 's' : n.terrain ? 't' : n.cascade ? 'c' : n.late ? 'l' : 'm');   // (ours, not #727's: what instance `row` is made of, for describe_scene_instance)
        if (hrec::wanted())   // (where a hit's coordinate and colour texture are: vk_rt_hitrec.h; the cut family's matrix where cut_note found one)
            hrec::place(row,
                        {n.tex_uv, n.g.ibuf, n.g.count, n.g.base_vertex, n.g.itype, n.skinned ? hrec::kSkinned : n.terrain ? hrec::kTerrain : hrec::kStatic,
                         n.c.format && n.c.format != kHoles && !n.skinned ? n.c.m : nullptr, census::colour_of(S.geo_material, S.slot_mean, GeoHash{}(n.g)), n.program, GeoHash{}(n.g), in.mask});
        if (S.log_frame)   // (a logged frame: every instance, to see what stays out of view)
            logf("vk: rt scene placed: prog %016llx %u idx mask %#x %s%s%s%s%s kept %u at %.2f %.2f %.2f geo %016llx vb %llx ib %llx bv %d rot %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
                 (unsigned long long)n.program, n.g.count, in.mask, n.skinned ? "skinned " : "", n.terrain ? "terrain " : "",
                 n.cascade ? "cascade " : "", n.late ? "late " : "", shown ? "shown" : "", kept_gen, m[3], m[7], m[11],
                 (unsigned long long)GeoHash{}(n.g), (unsigned long long)n.g.vbuf, (unsigned long long)n.g.ibuf, n.g.base_vertex,
                 m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10]);
        if (debug_mode()) {
            State::Placed pl{n.program, n.g.count, in.mask, n.skinned ? 's' : n.terrain ? 't' : n.cascade ? 'c' : n.late ? 'l' : 'm', {}};
            std::memcpy(pl.m, m, 48);
            S.placed_now.push_back(pl);
        }
        if (put_slot != inst::kNoSlot) return;   // (ours, not #727's: a stored instance is counted with the store's, once a frame)
        S.st_masks[n.mask == kCutout ? 1 : n.mask == kSkinned ? 2 : 0]++;
        if (cut) S.st_cut++;
        if (n.cascade) S.st_offview++;
    };
    constexpr uint64_t kPalettes = 4 << 20;
    uint64_t palettes_used = 0;
    std::unordered_map<uint64_t, std::pair<uint64_t, uint64_t>> palette_at;   // (by the palette's address: where it is in ours, its bytes)
    std::vector<uint8_t> palette_now;
    const size_t own = S.notes.size();
    const size_t carried = S.carried.size();
    if (S.gone_last) {
        static std::atomic<int> told{0};
        if (told++ < 20)
            logf("vk: rt scene: %u kept notes let go in a frame, their streams written since noted (%llu since the start; %zu statics left)",
                 S.gone_last, (unsigned long long)S.st_stale, S.statics.size() - S.statics_gone.size());
        S.gone_last = 0;
    }
    if (statics_orphaned(S.frame, S.gap_at, S.gap_from, S.static_frame, S.gap_stale, S.statics.size() - S.statics_gone.size())) {
        logf("vk: rt scene: no static shadow map batch %llu frames after a loading screen that wrote %llu of the area before's "
             "casters: its %zu others let go", (unsigned long long)kStaticWait, (unsigned long long)S.gap_stale,
             S.statics.size() - S.statics_gone.size());
        let_statics_go(S);
        S.gap_stale = 0;
    }
    if (!S.statics_gone.empty()) {   // (found last frame; statics are only added after, so their places stand)
        std::sort(S.statics_gone.begin(), S.statics_gone.end());
        S.statics_gone.erase(std::unique(S.statics_gone.begin(), S.statics_gone.end()), S.statics_gone.end());
        for (size_t i = S.statics_gone.size(); i-- > 0;)
            if (S.statics_gone[i] < S.statics.size()) S.statics.erase(S.statics.begin() + (ptrdiff_t)S.statics_gone[i]);
        S.statics_gone.clear();
        T.statics_stale = true;   // (ours, not #727's: the casters' indices moved)
    }
    // (ours, not #727's: with the store the loop over the static shadow map's casters is over those that need a look this frame: the ones with no slot (new, refused, the ground's patches, which are
    // placed each frame) and the stored ones whose turn it is. The lists are made again when the vector's indices moved, and extended by the casters it has gained)
    std::vector<uint32_t> static_work;
    if (persist) {
        if (T.statics_stale || T.static_known > S.statics.size()) {
            T.static_pending.clear();
            for (size_t i = 0; i < S.statics.size(); i++) {
                const Note& x = S.statics[i];
                if (x.inst && !x.terrain && T.kind(x.inst - 1) == inst::kStatic) T.set_aux(x.inst - 1, static_cast<uint32_t>(i));
                else T.static_pending.push_back(static_cast<uint32_t>(i));
            }
        } else {
            for (size_t i = T.static_known; i < S.statics.size(); i++) T.static_pending.push_back(static_cast<uint32_t>(i));
        }
        T.static_known = static_cast<uint32_t>(S.statics.size()), T.statics_stale = false;
        T.statics_work(frame, persist_check, static_work);
    }
    size_t static_i = 0;
    std::unordered_set<uint64_t> cloth_captured;   // (ours, not #727's: the places of the swaying draws that have a capture, this frame's or an earlier one's still kept: their rest shapes, remembered or static, are not placed)
    if (!S.cloth_keys.empty())
        for (const uint64_t key : S.cloth_mesh_keys)
            if (const auto found = S.meshes.find(key); found != S.meshes.end() && found->second.has_note && found->second.b.as) cloth_captured.insert(cloth_cell(found->second.note.program, found->second.note.g, found->second.note.m));
    const int64_t cost_main0 = cost_on ? prof_now() : 0;   // (ours, not #727's)
    for (size_t at = 0; at < own + carried + S.statics.size(); at++) {
        if (persist && at >= own + carried) {   // (ours, not #727's: the next caster that needs a look)
            if (static_i >= static_work.size()) break;
            at = own + carried + static_work[static_i++];
        }
        const Note& n = at < own ? S.notes[at] : at < own + carried ? S.carried[at - own] : S.statics[at - own - carried];
        if (at < own && n.plain && n.mask == kOpaque && !n.skinned && !n.terrain) {   // (ours, not #727's: a plain pre-pass draw: a hull of a cut-out object? hulls=0|1 (OFF by default); every candidate geometry is told once with the verdict and why)
            cut_rules::HullFacts hf;
            hf.plain = hf.opaque = true, hf.has_object = n.object != 0, hf.object_has_cutout = n.object && S.cut_objects.count(n.object);
            const auto gm = S.geo_material.find(GeoHash{}(n.g));
            hf.has_lit_slot = gm != S.geo_material.end() && gm->second.slot != 0;   // (the entry itself exists for every draw into the scene's colour, the pre-pass's too: the slot says a textured lit draw gave it a material)
            hf.lit_drawn = S.lit_geos.count(GeoHash{}(n.g)) != 0;
            {
                const auto first = S.plain_first.emplace(GeoHash{}(n.g), frame);
                hf.frames_seen = frame - first.first->second;
            }
            const cut_rules::Hull verdict = cut_rules::hull_verdict(hf);
            const bool take = verdict == cut_rules::Hull::kHull && hull_rule();
            if (verdict == cut_rules::Hull::kHull && S.hull_geos.size() < 4000) S.hull_geos.insert(GeoHash{}(n.g));
            if (verdict != cut_rules::Hull::kHasLitSlot && verdict != cut_rules::Hull::kLitDrawn && verdict != cut_rules::Hull::kTooYoung && S.hull_told.size() < 48 && (verdict == cut_rules::Hull::kHull || S.hull_told.size() < 16) && S.hull_told.insert(GeoHash{}(n.g)).second)
                logf("vk: rt scene: a plain pre-pass draw with no textured lit draw of its geometry (candidate hull): geometry %016llx, %d triangles, program %016llx, object block %#llx, colour write mask %x (0: a depth-only draw), seen by the pre-pass for %llu frames: %s%s", static_cast<unsigned long long>(GeoHash{}(n.g)), n.g.count / 3, static_cast<unsigned long long>(n.program),
                     static_cast<unsigned long long>(n.object), static_cast<unsigned>(n.cmask), static_cast<unsigned long long>(hf.frames_seen), cut_rules::hull_name(verdict), verdict == cut_rules::Hull::kHull && !take ? " (found, left in: hulls=0)" : "");
            if (take) {
                S.st_hull++, S.tot_hull++;
                continue;
            }
        }
        if (at >= own && !S.cloth_keys.empty() && n.program && S.cloth_keys.count(n.program) && (at < own + carried || cloth_captured.count(cloth_cell(n.program, n.g, n.m)))) {   // (ours, not #727's: a copy of the swaying cloth kept from before the capture took it: carried, a static shadow map caster)
            if (at >= own + carried && n.inst) T.release(n.inst - 1), S.statics[at - own - carried].inst = 0;
            continue;
        }
        census_src = at < own ? (n.cascade ? static_cast<int>(casters::kCascadeDraw) : n.late ? -3 : -1) : at < own + carried ? -3 : static_cast<int>(casters::kStaticMap);   // (ours, not #727's: for the census)
        if (persist && n.inst && at >= own + carried && !T.due(n.inst - 1, frame, persist_check)) continue;   // (ours, not #727's: a caster in its slot, not looked at this frame)
        const Geo& g = n.g;
        const uint64_t unit = (uint64_t)1 << g.itype, ibytes = (uint64_t)g.count * unit;
        // (a note not drawn this frame whose vertex or index stream was written since it was noted may hold other geometry
        // there now (after a teleport, the next area's). Built from it, the index stream's words would be read as indices past
        // the vertices: a GPU fault (device lost, 11-16: Kokiri's static shadow map's 3560 casters in the Market's first frame).
        // Noted before a loading screen: let go. Noted since (the area's own, its streams written as it streams in): its
        // indices read here first, and let go when one reaches past its vertices or they do not read. A static one is erased)
        if (at >= own && n.checked && (memory_written_since(guest_of(g.vbuf), g.vsize, n.noted) || memory_written_since(guest_of(g.ibuf), ibytes, n.noted))) {
            const bool before_gap = n.noted_frame <= S.gap_from;
            bool bad = before_gap || n.terrain || n.skinned || !g.stride || g.count <= 0;
            uint64_t top = 0, verts = g.stride ? g.vsize / g.stride : 0;
            bool read = false;
            if (!bad) {
                std::vector<uint8_t> words((size_t)g.count << g.itype);
                read = ub_read(g.ibuf, words.data(), words.size());
                for (int32_t i = 0; read && i < g.count; i++) {
                    uint32_t v = 0;
                    std::memcpy(&v, words.data() + ((size_t)i << g.itype), (size_t)1 << g.itype);
                    top = std::max<uint64_t>(top, (uint64_t)v + (uint64_t)(int64_t)g.base_vertex);
                }
                bad = !read || top >= verts;
            }
            if (bad) {
                if (at >= own + carried) S.statics_gone.push_back(at - own - carried), S.gap_stale += before_gap;
                if (n.inst) T.release(n.inst - 1);   // (ours, not #727's)
                S.st_stale++, S.gone_last++;
                static std::atomic<int> told{0};
                if (told++ < 8)
                    logf("vk: rt scene: a %s note's streams were written since it was noted: let go (program %016llx, %d indices; %s)",
                         at >= own + carried ? "static shadow map" : "carried", (unsigned long long)n.program, g.count,
                         before_gap ? "noted before a loading screen"
                         : !read    ? "they do not read"
                                    : "the largest index there now past its vertices");
                if (!before_gap && read && told <= 8)
                    logf("vk: rt scene:   (the largest index %llu, the vertices %llu)", (unsigned long long)top, (unsigned long long)verts);
                continue;
            }
            // (its indices stand within its vertices: it may be built again from them; not read again until written again)
            if (at >= own + carried) S.statics[at - own - carried].noted = memory_generation();
        }
        if (at >= own && at < own + carried) {
            if (S.geos.count(GeoHash{}(g))) continue;   // (drawn in time this frame)
            S.st_carried++;
        }
        if (n.skinned) {
            // (a skinned draw: a bottom level of its own, built again this frame from its vertices as its bones have them now)
            const uint64_t gh = GeoHash{}(g);
            uint64_t h = mix(gh, n.k.bones);
            for (int i : {3, 7, 11}) {
                uint32_t w;
                std::memcpy(&w, &n.m[i], 4);
                h = mix(h, w);
            }
            if (!placed.insert(h).second || !make_skin(S)) continue;   // (the same character drawn again by a later pass)
            // (which object of this geometry it is: the one not drawn yet this frame whose bones were nearest, within 4 m. By
            // the order of the draws instead, an object the game culls gives its bottom level to the next one)
            float anchor[3]{};
            bool anchored = false;
            if (n.k.nbones && n.k.nbones <= 1024) {
                const uint64_t pbytes = (uint64_t)n.k.nbones * 48;
                const float* bone = nullptr;
                if (n.palette.size() >= pbytes) {
                    bone = (const float*)n.palette.data();
                } else {
                    palette_now.resize(pbytes);
                    if (ub_read(n.k.bones, palette_now.data(), pbytes)) bone = (const float*)palette_now.data();
                }
                if (bone) {
                    double sum[3]{};
                    for (uint32_t j = 0; j < n.k.nbones; j++)
                        for (int i = 0; i < 3; i++) sum[i] += bone[j * 12 + i * 4 + 3];
                    for (int i = 0; i < 3; i++) anchor[i] = (float)(sum[i] / n.k.nbones) + n.m[i * 4 + 3];
                    anchored = std::isfinite(anchor[0]) && std::isfinite(anchor[1]) && std::isfinite(anchor[2]);
                }
            }
            uint64_t skey = 0;
            if (anchored) {
                auto& keys = S.skin_keys[gh];
                float best = 4.0f * 4.0f;
                bool again = false;   // (the same object drawn again this frame by another pass, its palette elsewhere: one is enough)
                for (size_t i = 0; i < keys.size();) {
                    const auto f = S.skins.find(keys[i]);
                    if (f == S.skins.end()) {   // (let go of: no more its)
                        keys[i] = keys.back(), keys.pop_back();
                        continue;
                    }
                    float d = 0;
                    for (int j = 0; j < 3; j++) d += (f->second.anchor[j] - anchor[j]) * (f->second.anchor[j] - anchor[j]);
                    if (f->second.drawn == frame) again |= d < 0.25f * 0.25f;
                    else if (d < best) best = d, skey = keys[i];
                    i++;
                }
                if (again) continue;
                if (!skey) keys.push_back(skey = mix(gh ^ 0x5ce1ull, ++S.skin_serial));
            } else {
                skey = mix(gh, nth[gh]++);
            }
            Blas& b = S.skins[skey];
            b.used = frame;
            if (anchored) {
                std::memcpy(b.anchor, anchor, sizeof anchor);
                if (b.drawn != frame) b.seen++;
                b.drawn = frame;
                Note& kept = S.skin_notes[skey];
                kept = n;
                kept.palette.clear();
                if (S.log_frame)
                    logf("vk: rt scene skin object: drawn prog %016llx %u idx key %016llx seen %u at %.2f %.2f %.2f", (unsigned long long)n.program,
                         g.count, (unsigned long long)skey, b.seen, anchor[0], anchor[1], anchor[2]);
            }
            if (frame < b.retry) continue;
            if (!b.vertices && !(b.vertices = vertices_of(g))) {
                b.retry = frame + 300;
                if (S.log_frame)
                    logf("vk: rt scene log: a skinned draw of program %016llx left out: its %d indices at %#llx reach past its vertices "
                         "(%#llx + %#llx, stride %u, base %d) or do not read",
                         (unsigned long long)n.program, g.count, (unsigned long long)g.ibuf, (unsigned long long)g.vbuf,
                         (unsigned long long)g.vsize, g.stride, g.base_vertex);
                continue;
            }
            if (S.log_frame)
                logf("vk: rt scene log: skinned %016llx: %d indices, %u vertices from %d, %u bones, sets %u formats %#x, origin %.2f %.2f %.2f, "
                     "mask %u",
                     (unsigned long long)n.program, g.count, b.vertices, g.base_vertex, n.k.nbones, n.k.sets, n.k.formats, n.m[3], n.m[7],
                     n.m[11], n.mask);
            const uint32_t prims = (uint32_t)g.count / 3;
            Build k{};
            k.b = nullptr;
            k.geo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            k.geo.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            k.geo.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
            auto& t = k.geo.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, t.vertexStride = 12, t.maxVertex = b.vertices - 1;
            t.indexType = g.itype == 1 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            k.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            k.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            k.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | data_access();
            k.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            k.info.geometryCount = 1, k.info.pGeometries = &k.geo;
            if (!b.as) {
                VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
                as_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &k.info, &prims, &sz);
                b.scratch = (sz.buildScratchSize + scratch_align - 1) / scratch_align * scratch_align;
                if (b.scratch > S.scratch_bytes ||
                    !make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sz.accelerationStructureSize, b.as, b.buffer, b.memory, &b.address)) {
                    b.retry = frame + 600;
                    continue;
                }
                b.bytes = sz.accelerationStructureSize;
                S.blas_bytes += b.bytes;
            }
            const uint64_t bytes = ((uint64_t)b.vertices * 12 + 15) & ~15ull;
            bool fresh = false;
            if (arena_used + bytes <= S.arena_bytes && scratch_used + b.scratch <= S.scratch_bytes) {
                const uint64_t va = guest_address(g.vbuf, g.vsize), ia = guest_address(g.ibuf, ibytes);
                // (the palette as the draw reads it: guest memory with the stream's uniform updates over it (ub_read), written
                // into a buffer of ours, once a palette a frame. Read where the game has it, by its address, a palette the
                // stream updates after the submit was not there yet: RX_VK_RT_PALETTE_COPY=0 does that. A carried draw's is
                // the copy taken when it was drawn)
                static const bool copy = env_int("RX_VK_RT_PALETTE_COPY", 1) != 0;
                uint64_t ba = 0;
                const uint64_t pbytes = (uint64_t)n.k.nbones * 48;
                if (n.palette.empty() && !copy) {
                    ba = guest_address(n.k.bones, pbytes);
                } else if (const auto had = n.palette.empty() ? palette_at.find(n.k.bones) : palette_at.end();
                           had != palette_at.end() && had->second.second >= pbytes) {
                    ba = S.palettes_address + had->second.first;
                } else if (palettes_used + pbytes <= kPalettes) {
                    if (!S.palettes && create_device_buffer(kPalettes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                                                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                                            S.palettes, S.palettes_memory))
                        S.palettes_address = address_of(S.palettes);
                    const uint8_t* data = n.palette.data();
                    if (n.palette.empty()) {
                        palette_now.resize(pbytes);
                        data = ub_read(n.k.bones, palette_now.data(), pbytes) ? palette_now.data() : nullptr;
                    }
                    if (S.palettes_address && data) {
                        vkCmdUpdateBuffer(cmd, S.palettes, palettes_used, pbytes, data);
                        ba = S.palettes_address + palettes_used;
                        if (n.palette.empty()) palette_at[n.k.bones] = {palettes_used, pbytes};
                        palettes_used += (pbytes + 15) & ~15ull;
                    }
                }
                if (va && ia && ba && !(va % 4) && !(ba % 4) && !(ia % unit)) {
                    SkinPush sp{};
                    sp.origin[0] = n.m[3], sp.origin[1] = n.m[7], sp.origin[2] = n.m[11];
                    sp.vertices = va + (uint64_t)g.base_vertex * g.stride, sp.bones = ba, sp.result = S.arena_address + arena_used;
                    sp.nbones = n.k.nbones, sp.stride = g.stride / 4, sp.count = b.vertices, sp.pos = g.pos, sp.sets = n.k.sets;
                    for (int i = 0; i < 2; i++) sp.joints[i] = n.k.joints[i], sp.weights[i] = n.k.weights[i];
                    sp.formats = n.k.formats;
                    skin_jobs.push_back(sp);
                    t.vertexData.deviceAddress = S.arena_address + arena_used;
                    t.indexData.deviceAddress = ia;
                    k.info.dstAccelerationStructure = b.as;
                    k.info.scratchData.deviceAddress = S.scratch_address + scratch_used;
                    k.range.primitiveCount = prims;
                    arena_used += bytes, scratch_used += b.scratch, skin_tris += prims;
                    builds.push_back(k);
                    b.built = frame;
                    fresh = true;
                } else {
                    b.retry = frame + 120;   // (its memory is in no pool now)
                }
            } else {
                waiting++;
            }
            if (S.log_frame)
                logf("vk: rt scene log:   -> %s, its bottom level %#llx (%llu KB, scratch %llu KB), arena at %llu KB, instance %zu%s",
                     fresh ? "skinned and built" : b.built ? "kept as last built" : "not built", (unsigned long long)b.address,
                     (unsigned long long)(b.bytes >> 10), (unsigned long long)(b.scratch >> 10), (unsigned long long)(arena_used >> 10),
                     instances.size(), at >= own + carried ? " (static map)" : at >= own ? " (carried)" : "");
            if (!fresh && !b.built) continue;   // (one not skinned this frame keeps the pose it was last built with)
            static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            // (a skinned cut-out's triangles and their coordinates do not change with the pose: the bits made for the draw serve every pose)
            hit::Why why;
            const hit::Region bits = cut_bits(n, frame, &why);
            place(n, identity, b.address, false, false, 0, bits, why);
            continue;
        }
        if (n.terrain) {
            // (a terrain patch: a bottom level of its own, built again when what places its vertices changed: the camera's
            // distance morphs them between levels of detail)
            const uint64_t gh = GeoHash{}(g);
            uint64_t ph = mix(mix(gh, n.tex), n.c.tex);
            for (size_t i = 0; i < offsetof(TerrainPush, stride) - offsetof(TerrainPush, place); i += 8) {
                uint64_t w;
                std::memcpy(&w, (const uint8_t*)n.t.place + i, 8);
                ph = mix(ph, w);
            }
            if (!placed.insert(ph).second || !make_terrain(S) || !make_skin(S)) continue;   // (the arena is the skinning's)
            Strip& sp = S.strips[g];
            if (!sp.buffer) {
                if (frame < sp.retry) continue;
                if (!strip_make(g, n.restart, sp)) {
                    sp.retry = frame + 600;
                    continue;
                }
            }
            const uint64_t hole_key = mix(gh ^ 0x7e44a1ull, nth[gh]);   // (ours, not #727's: this patch's range of hole bits, vk_rt_holes.h)
            Blas& b = S.skins[mix(gh ^ 0x7e44a1ull, nth[gh]++)];
            b.used = frame, b.vertices = sp.vertices;
            if (frame < b.retry) continue;
            const uint32_t prims = sp.count / 3;
            static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            hit::Region hole_bits;   // (ours, not #727's: its holes as bits, where the device has no micromaps)
            if (b.built && b.params == ph) {   // (nothing moved it)
                if (n.c.format == kHoles && (scene_alpha() && holes::wanted())) hole_bits = holes::keep(hole_key, frame);
                place(n, identity, b.address, false, false, 0, hole_bits, n.c.format == kHoles ? hit::Why::kHoles : hit::Why::kNone);
                continue;
            }
            Build k{};
            k.b = nullptr;
            k.geo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            k.geo.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            k.geo.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
            auto& t = k.geo.geometry.triangles;
            t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, t.vertexStride = 12, t.maxVertex = b.vertices - 1;
            t.indexType = VK_INDEX_TYPE_UINT32;
            k.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            k.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            k.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | data_access();
            k.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            k.info.geometryCount = 1, k.info.pGeometries = &k.geo;
            // (its holes: a micromap from the patch's map, built with it. holes_note says why)
            static const uint32_t hole_level = (uint32_t)std::clamp(env_int("RX_VK_RT_CUT_LEVEL", 4), 3, 5);
            const uint32_t hole_words = (1u << (2 * hole_level)) / 32;
            const uint64_t hole_bytes = ((uint64_t)prims * (hole_words * 4 + 8) + 15) & ~15ull;
            VkImageView hole_view = VK_NULL_HANDLE;
            if (n.c.format == kHoles && make_omm(S) && S.holes && S.point && hole_bytes <= S.omm_arena_bytes) {
                nvn_tex nt;
                nvn_view nv;
                bool has_view = false;
                if (texture_of((int)(n.c.tex & 0xFFFFF), &nt, &nv, &has_view))
                    if (Texture* mt = texture_get(&nt, true))
                        hole_view = texture_view(mt, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
            }
            if ((hole_view != VK_NULL_HANDLE) != b.cut) drop_blas(S, b), b.cut = hole_view != VK_NULL_HANDLE;
            VkMicromapBuildInfoEXT mb{VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT};
            if (b.cut) {
                k.usage = {prims, hole_level, VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT};
                mb.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT, mb.flags = VK_BUILD_MICROMAP_PREFER_FAST_BUILD_BIT_EXT;
                mb.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT, mb.usageCountsCount = 1, mb.pUsageCounts = &k.usage;
                if (!b.mm) {
                    VkMicromapBuildSizesInfoEXT ms{VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
                    mm_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &mb, &ms);
                    b.mm_scratch = (ms.buildScratchSize + 255) & ~255ull;
                    VkMicromapCreateInfoEXT mc{VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT};
                    mc.size = ms.micromapSize, mc.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
                    if (b.mm_scratch > S.omm_scratch_bytes ||
                        !create_device_buffer(std::max<uint64_t>(ms.micromapSize, 256),
                                              VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, b.mm_buffer,
                                              b.mm_memory)) {
                        b.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                        continue;
                    }
                    mc.buffer = b.mm_buffer;
                    if (mm_create(dev.device, &mc, nullptr, &b.mm) != VK_SUCCESS) {
                        destroy_buffer(b.mm_buffer, b.mm_memory);
                        b.mm = VK_NULL_HANDLE, b.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                        continue;
                    }
                }
                k.cards = true;
                k.omm = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT};
                k.omm.indexType = VK_INDEX_TYPE_NONE_KHR, k.omm.usageCountsCount = 1, k.omm.pUsageCounts = &k.usage, k.omm.micromap = b.mm;
                t.pNext = &k.omm;   // (for the size's query; set again where the builds are recorded)
            }
            if (!b.as) {
                VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
                as_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &k.info, &prims, &sz);
                b.scratch = (sz.buildScratchSize + scratch_align - 1) / scratch_align * scratch_align;
                if (b.scratch > S.scratch_bytes ||
                    !make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sz.accelerationStructureSize, b.as, b.buffer, b.memory, &b.address)) {
                    b.retry = frame + 600;
                    continue;
                }
                b.bytes = sz.accelerationStructureSize;
                S.blas_bytes += b.bytes;
            }
            const uint64_t bytes = ((uint64_t)b.vertices * 12 + 15) & ~15ull;
            bool fresh = false;
            if (arena_used + bytes <= S.arena_bytes && scratch_used + b.scratch <= S.scratch_bytes &&
                (!b.cut || (S.omm_arena_used + hole_bytes <= S.omm_arena_bytes && omm_scratch_used + b.mm_scratch <= S.omm_scratch_bytes))) {
                // (the height texture as the vertex stage samples it: its first level, linear)
                VkImageView hv = VK_NULL_HANDLE;
                nvn_tex nt;
                nvn_view nv;
                bool has_view = false;
                if (texture_of((int)(n.tex & 0xFFFFF), &nt, &nv, &has_view))
                    if (Texture* ht = texture_get(&nt, true))
                        hv = texture_view(ht, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample);
                const uint64_t va = guest_address(g.vbuf, g.vsize);
                if (va && hv && !(va % 4)) {
                    TerrainJob j;
                    j.push = n.t, j.view = hv;
                    j.push.vertices = va + (uint64_t)g.base_vertex * g.stride + g.pos, j.push.result = S.arena_address + arena_used;
                    j.push.stride = g.stride / 4, j.push.count = b.vertices;
                    terrain_jobs.push_back(j);
                    if (n.c.format == kHoles && (scene_alpha() && holes::wanted())) {   // (ours, not #727's: the patch's map as bits, baked after its vertices are written)
                        holes::Map hm;
                        std::memcpy(hm.m, n.c.m, sizeof hm.m), hm.threshold = n.c.threshold, hm.handle = n.c.tex;
                        hole_bits = holes::patch(hole_key, hm, prims, b.vertices, S.arena_address + arena_used, sp.address, frame);
                    } else if (n.terrain && (scene_alpha() && holes::wanted())) {
                        holes::note_none();
                    }
                    t.vertexData.deviceAddress = S.arena_address + arena_used;
                    t.indexData.deviceAddress = sp.address;
                    k.info.dstAccelerationStructure = b.as;
                    k.info.scratchData.deviceAddress = S.scratch_address + scratch_used;
                    k.range.primitiveCount = prims;
                    if (b.cut) {   // (after the patch's vertices are placed: the map read at each micro-triangle's place)
                        CutJob cj{};
                        cj.push.vertices = S.arena_address + arena_used, cj.push.indices = sp.address;
                        cj.push.data = S.omm_arena_address + S.omm_arena_used, cj.push.triangles = cj.push.data + (uint64_t)prims * hole_words * 4;
                        std::memcpy(cj.push.m, n.c.m, sizeof cj.push.m);
                        cj.push.threshold = n.c.threshold, cj.push.stride = 12, cj.push.vbytes = b.vertices * 12;
                        cj.push.count = prims, cj.push.format = kHoles, cj.push.level = hole_level, cj.push.wide = 1;
                        cj.view = hole_view, cj.holes = true;
                        cut_jobs.push_back(cj);
                        mb.dstMicromap = b.mm;
                        mb.data.deviceAddress = cj.push.data;
                        mb.triangleArray.deviceAddress = cj.push.triangles, mb.triangleArrayStride = 8;
                        mb.scratchData.deviceAddress = S.omm_scratch_address + omm_scratch_used;
                        micromaps.push_back(mb);
                        micromap_usage.push_back(k.usage);
                        S.omm_arena_used += hole_bytes, omm_scratch_used += b.mm_scratch;
                        S.st_holes++;
                    }
                    arena_used += bytes, scratch_used += b.scratch, terrain_tris += prims;
                    builds.push_back(k);
                    b.built = frame, b.params = ph;
                    fresh = true;
                } else {
                    b.retry = frame + 120;
                }
            } else {
                waiting++;
            }
            if (!fresh && !b.built) continue;
            place(n, identity, b.address, false, false, 0, hole_bits, n.c.format == kHoles ? hit::Why::kHoles : hit::Why::kNone);
            continue;
        }
        Blas& b = S.blas[g];
        b.used = frame;
        if (!b.as && !S.freed_at.empty()) {   // (ours, not #727's: a geometry our passes freed, wanted again: counted, and how soon)
            if (const auto fr = S.freed_at.find(g); fr != S.freed_at.end()) {
                S.st_thrash++, S.tot_thrash++;
                if (frame - fr->second <= 1800) S.st_thrash_quick++, S.tot_thrash_quick++;
                S.freed_at.erase(fr);
            }
        }
        bool stale = !b.built;
        if (b.built && b.queued != frame &&
            (memory_written_since(guest_of(g.vbuf), g.vsize, b.gen) || memory_written_since(guest_of(g.ibuf), ibytes, b.gen)))
            stale = true, b.shown = false, inst::store().bottom_changed(&b, false);   // (other geometry in that memory now; the last: ours, not #727's)
        // (drawn by the scene's own pre-pass: when later only a cascade draws it, it is the world out of view, no blocker.
        // Kept with the bottom level, so it goes when the geometry does: a set of addresses outlived the area they were of)
        if (!n.cascade && !n.late) {
            if (!b.shown) inst::store().bottom_changed(&b, false);   // (ours, not #727's: its caster slots are kCaster now, not kBlocker)
            b.shown = true;
        }
        if (stale && b.compacted && b.queued != frame) drop_blas(S, b);   // (ours, not #727's: rebuilt from changed memory: the compacted structure is smaller than a build needs: given up whole, a full-size one is made below)
        if (stale && b.queued != frame && frame >= b.retry) {
            const uint32_t prims = (uint32_t)g.count / 3;
            Build k{};
            k.b = &b;
            k.geo = geometry_of(g, 0, 0);
            k.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
            k.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            k.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR | data_access();
            k.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
            k.info.geometryCount = 1, k.info.pGeometries = &k.geo;
            // (an alpha-tested model: a micromap of its triangles' opacity, made with the bottom level and built again with
            // it. Its texture is the one the draw samples now; without it, or the extension, whole triangles as before)
            static const uint32_t cut_level = (uint32_t)std::clamp(env_int("RX_VK_RT_CUT_LEVEL", 4), 3, 5);
            const uint32_t cut_words = (1u << (2 * cut_level)) / 32;
            const uint64_t cut_bytes = ((uint64_t)prims * (cut_words * 4 + 8) + 15) & ~15ull;
            VkImageView cut_view = VK_NULL_HANDLE;
            uint64_t cut_vertices = 0;
            if (n.c.format && make_omm(S) && S.cut && S.repeat && cut_bytes <= S.omm_arena_bytes) {
                nvn_tex nt;
                nvn_view nv;
                bool has_view = false;
                if ((cut_vertices = guest_address(n.c.buf, n.c.size)) && texture_of((int)(n.c.tex & 0xFFFFF), &nt, &nv, &has_view))
                    if (Texture* t = texture_get(&nt, true))
                        cut_view = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample);
            }
            if ((cut_view != VK_NULL_HANDLE) != b.cut) drop_blas(S, b), b.cut = cut_view != VK_NULL_HANDLE;
            VkMicromapBuildInfoEXT mb{VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT};
            if (b.cut) {
                k.usage = {prims, cut_level, VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT};
                mb.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT, mb.flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
                mb.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT, mb.usageCountsCount = 1, mb.pUsageCounts = &k.usage;
                if (!b.mm) {
                    VkMicromapBuildSizesInfoEXT ms{VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
                    mm_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &mb, &ms);
                    b.mm_scratch = (ms.buildScratchSize + 255) & ~255ull;
                    VkMicromapCreateInfoEXT mc{VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT};
                    mc.size = ms.micromapSize, mc.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
                    if (b.mm_scratch > S.omm_scratch_bytes ||
                        !create_device_buffer(std::max<uint64_t>(ms.micromapSize, 256),
                                              VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, b.mm_buffer,
                                              b.mm_memory)) {
                        b.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                        continue;
                    }
                    mc.buffer = b.mm_buffer;
                    if (mm_create(dev.device, &mc, nullptr, &b.mm) != VK_SUCCESS) {
                        destroy_buffer(b.mm_buffer, b.mm_memory);
                        b.mm = VK_NULL_HANDLE, b.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                        continue;
                    }
                }
                k.cards = true;
                k.omm = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT};
                k.omm.indexType = VK_INDEX_TYPE_NONE_KHR, k.omm.usageCountsCount = 1, k.omm.pUsageCounts = &k.usage, k.omm.micromap = b.mm;
                k.geo.geometry.triangles.pNext = &k.omm;   // (for the size's query; set again where the builds are recorded)
            }
            // (ours, not #727's: blascompact=1: a structure made new here, for a model without a micromap, is made for builds with ALLOW_COMPACTION, and every later build of it has the flag too: the size asked for with the flag is the one the structure is made for. One made before the word was on, or with a micromap, never has it)
            if (!b.as && compact_wanted(S) && !b.cut) b.compact_flag = true;
            if (b.compact_flag) k.info.flags |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR, k.compactable = true;
            if (!b.as) {
                VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
                as_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &k.info, &prims, &sz);
                b.scratch = (sz.buildScratchSize + scratch_align - 1) / scratch_align * scratch_align;
                if (b.scratch > S.scratch_bytes ||
                    !make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sz.accelerationStructureSize, b.as, b.buffer, b.memory, &b.address)) {
                    b.retry = frame + 600;   // (too large for the scratch buffer, or no memory now)
                    static std::atomic<int> told{0};
                    if (told++ < 8)
                        logf("vk: rt scene: a bottom level of %u triangles was not made (%llu KB, scratch %llu KB of %llu)", prims,
                             (unsigned long long)(sz.accelerationStructureSize >> 10), (unsigned long long)(b.scratch >> 10),
                             (unsigned long long)(S.scratch_bytes >> 10));
                    continue;
                }
                b.bytes = sz.accelerationStructureSize;
                S.blas_bytes += b.bytes;
            }
            // (within the frame's budget; one over it waits for a later frame, its draw left out of this top level unless an
            // earlier build of it stands)
            if (scratch_used + b.scratch <= S.scratch_bytes && (tris + prims <= tris_a_frame || builds.empty()) &&
                (!b.cut || (S.omm_arena_used + cut_bytes <= S.omm_arena_bytes && omm_scratch_used + b.mm_scratch <= S.omm_scratch_bytes))) {
                const uint64_t va = guest_address(g.vbuf, g.vsize), ia = guest_address(g.ibuf, ibytes);
                if (va && ia && !(va % 2) && !(ia % unit)) {
                    k.geo = geometry_of(g, va, ia);
                    k.info.dstAccelerationStructure = b.as;
                    k.info.scratchData.deviceAddress = S.scratch_address + scratch_used;
                    k.range.primitiveCount = prims, k.range.firstVertex = (uint32_t)g.base_vertex;
                    scratch_used += b.scratch, tris += prims;
                    b.queued = frame;
                    if (b.cut) {
                        CutJob j{};
                        const uint64_t ua = cut_vertices + n.c.offset;
                        j.push.vertices = ua & ~3ull, j.push.vskew = (uint32_t)(ua & 3), j.push.indices = ia & ~3ull, j.push.iskew = (uint32_t)(ia & 3);
                        j.push.data = S.omm_arena_address + S.omm_arena_used, j.push.triangles = j.push.data + (uint64_t)prims * cut_words * 4;
                        std::memcpy(j.push.m, n.c.m, sizeof j.push.m);
                        j.push.threshold = n.c.threshold, j.push.stride = n.c.stride;
                        j.push.vbytes = (uint32_t)std::min<uint64_t>(n.c.size - n.c.offset + j.push.vskew, UINT32_MAX);
                        j.push.base_vertex = (uint32_t)g.base_vertex, j.push.count = prims, j.push.format = n.c.format;
                        j.push.level = cut_level, j.push.wide = g.itype == 2;
                        j.view = cut_view;
                        cut_jobs.push_back(j);
                        mb.dstMicromap = b.mm;
                        mb.data.deviceAddress = j.push.data;
                        mb.triangleArray.deviceAddress = j.push.triangles, mb.triangleArrayStride = 8;
                        mb.scratchData.deviceAddress = S.omm_scratch_address + omm_scratch_used;
                        micromaps.push_back(mb);
                        micromap_usage.push_back(k.usage);
                        S.omm_arena_used += cut_bytes, omm_scratch_used += b.mm_scratch;
                        S.st_cut_built++;
                    }
                    builds.push_back(k);
                } else {
                    b.retry = frame + 120;   // (its memory is in no pool now)
                }
            } else {
                waiting++;
            }
        }
        if (!b.built && b.queued != frame) continue;
        // (once at a place, to about a millimetre: a cascade's draw of what the pre-pass drew has another origin and a matrix
        // moved by it, the same place but for the rounding)
        uint64_t h = GeoHash{}(g);
        for (int i = 0; i < 12; i++) h = mix(h, (uint64_t)(int64_t)std::llround((double)n.m[i] * 1024.0));
        // (the camera's draw is remembered also when a cascade's placed it at this place first: the cascades draw before it)
        if (remember && at < own && n.cascade && !n.late && !n.skinned && !n.terrain && S.cam.valid) {   // (ours, not #727's: a sun cascade drew this key: the copy is still in the game; and how far the cascades draw)
            if (!S.remembered.empty())
                if (const auto f = S.remembered.find(h); f != S.remembered.end()) f->second.cseen = frame, f->second.cascade_known = true;
            float d2 = 0;
            for (int i = 0; i < 3; i++) d2 += (n.m[i * 4 + 3] - S.cam.eye[i]) * (n.m[i * 4 + 3] - S.cam.eye[i]);
            casc_dists.push_back(std::sqrt(d2));
        }
        if (remember && at < own && !n.cascade && !n.late && !n.skinned && !n.terrain) {
            Remembered& r = S.remembered[h];
            const bool new_run = r.seen + 2 < frame;   // (ours, not #727's: not drawn the frame before: a run of draws begins)
            if (r.seen != frame) r.frames++, r.seen = frame;
            if (new_run) r.streak = frame;
            if (r.frames == 1) r.n = n, r.cseen = frame, r.sphere = geo_sphere(n.g, n.m, r.sc, &r.sr);   // (the sphere: ours, not #727's)
            if (swap_eval && r.sphere && drawn_now.size() < 1500) drawn_now.push_back({h, {r.sc[0], r.sc[1], r.sc[2]}, r.sr, r.seen, r.streak});   // (ours, not #727's)
            if (S.cam.valid) {   // (ours, not #727's: how far the camera was from it when it last drew it)
                float d2 = 0;
                for (int i = 0; i < 3; i++) d2 += (n.m[i * 4 + 3] - S.cam.eye[i]) * (n.m[i * 4 + 3] - S.cam.eye[i]);
                r.seen_d = std::sqrt(d2);
            }
            if (persist && r.frames == 1) T.pending.push_back(h);   // (ours, not #727's: looked at each frame until it has a slot)
        }
        const bool stored = persist && n.inst && at >= own + carried;   // (ours, not #727's: a stored caster is written again in its slot, its place found before)
        probe_store = persist && at >= own + carried;
        if (!stored && (!placed.insert(h).second || !near_first(g, n.m, at >= own))) {
            probe_store = false;
            continue;
        }
        probe_store = false;
        if (stored) {
            put_slot = n.inst - 1;
        } else if (persist && at < own + carried) {   // (ours, not #727's: the kept instances at this place stand aside while the camera's is drawn)
            const inst::Near nr = inst::near_of(GeoHash{}(g), n.m);
            T.hide_for(h, nr, near_dedupe);
            if (persist_check) own_now.push_back({h, nr});
        } else if (persist) {   // (ours, not #727's: a new caster takes a slot)
            const uint32_t slot = T.alloc(h, inst::near_of(GeoHash{}(g), n.m), inst::kStatic, &b, 60000, false);
            if (slot == inst::kNoSlot) continue;
            S.statics[at - own - carried].inst = slot + 1;
            T.set_aux(slot, static_cast<uint32_t>(at - own - carried));
            put_slot = slot;
        }   // (what follows is as it was)
        hit::Why why;
        const hit::Region bits = cut_bits(n, frame, &why);
        place(n, n.m, b.address, b.mm != VK_NULL_HANDLE && b.cut, b.shown, at >= own ? std::max<uint32_t>(b.gen, 1) : 0, bits, why);
        put_slot = inst::kNoSlot;
    }
    if (persist)   // (ours, not #727's: those still with no slot, and the ground's patches, are looked at next frame)
        for (const uint32_t i : static_work)
            if (i < S.statics.size() && (S.statics[i].terrain || !S.statics[i].inst)) T.static_pending.push_back(i);
    if (cost_on) S.cost.main += prof_now() - cost_main0, S.cost.own += own + carried, S.cost.statics += persist ? static_work.size() : S.statics.size();   // (ours, not #727's)
    // (the static models the camera's pass has drawn and does not now: out of its view, they still stand and cast. The game
    // culls each pass to its own view, and indoors no cascade draws what is over the camera: inside the Temple of Time the
    // vault was in the top level only while looked at, and the sun's rays reached the floor. Kept at their place as casters
    // (kCaster; a cutout stays one) until their memory is written again, their bottom level is gone, frames pass with no
    // scene (a loading screen: the next area's models stand at the same coordinates) or the camera jumps. What
    // moves is at a place for a frame and is not kept: eight frames at one place make it a thing of the world.
    // RX_VK_RT_REMEMBER=0: only what is drawn this frame)
    if (remember) {
        // (the camera 30 m away from a frame to the next: a cut or a warp within the area. What was seen from the other
        // place is let go rather than trusted)
        float jump = 0;
        for (int i = 0; i < 3; i++) jump += (S.cam.eye[i] - S.remembered_eye[i]) * (S.cam.eye[i] - S.remembered_eye[i]);
        std::memcpy(S.remembered_eye, S.cam.eye, sizeof S.remembered_eye);
        if (emitters::wanted()) emitters::camera(S.cam.eye, frame);   // (another area lets our lights go)
        static const bool jump_clear_env = env_int("RX_VK_RT_JUMP_CLEAR", 0) != 0;
        const int jump_word = casters::jumpclear_word();
        const bool jump_clear = jump_word >= 0 ? jump_word != 0 : jump_clear_env;   // (ours, not #727's: jumpclear=1 lets the remembered models go at a 30 m jump with no loading screen, as it did: a free camera, a cut between two views of one place is not another area)
        if (!(jump <= 30.0f * 30.0f) && !jump_clear) S.st_jump_kept++, S.tot_jump_kept += S.remembered.size();
        else if (!(jump <= 30.0f * 30.0f) && !S.preloaded) S.st_jump_cleared++, S.remembered.clear(), S.skin_notes.clear(), inst::release_logged(inst::kRemembered, "the camera jumped more than 30 m"), T.pending.clear(), T.dormant.clear();   // (the last: ours, not #727's)
        else if (!(jump <= 30.0f * 30.0f)) {   // (ours, not #727's: the preload set stands: what the camera saw is let go, what was marked as the area's is not)
            for (auto r = S.remembered.begin(); r != S.remembered.end();) {
                if (r->second.preload) {
                    ++r;
                    continue;
                }
                if (r->second.inst && r->second.inst != kDormant) T.release(r->second.inst - 1);
                r = S.remembered.erase(r);
            }
            S.skin_notes.clear(), T.pending.clear(), T.dormant.clear();
            for (const auto& kv : S.remembered)
                if (!kv.second.inst || kv.second.inst == kDormant) T.pending.push_back(kv.first);
            logf("vk: rt inst: the camera jumped more than 30 m: the remembered models are let go but the preload set's %u", S.preloaded);
        }
        // (ours, not #727's: keptgone=0|1, RX_VK_RT_KEPT_GONE (default OFF since 2026-11-17, a word or the variable turns it on), RX_VK_RT_KEPT_GONE_FRAMES (20): rt_kept_gone.h. A copy the game no longer draws while its place is in view is let go: the game culls what is hidden, so in view and not drawn is no proof, and the rule stays off until a run proves it)
        static const bool gone_env = env_int("RX_VK_RT_KEPT_GONE", 0) != 0;   // (off since 2026-11-17: in view and not drawn is not "gone": the game culls what is hidden)
        static const uint32_t gone_frames = static_cast<uint32_t>(std::clamp(env_int("RX_VK_RT_KEPT_GONE_FRAMES", 20), 4, 600));
        const int gone_word = casters::keptgone_word();
        const bool gone_on = (gone_word >= 0 ? gone_word != 0 : gone_env) && S.cam.valid;
        kept_gone::View kgv;
        kgv.vp = S.cam.vp, kgv.frame = frame, kgv.frames = gone_frames, kgv.cascade_reach = gone_on ? kept_gone::percentile(casc_dists, 0.9f) : 0.0f;
        std::memcpy(kgv.eye, S.cam.eye, sizeof kgv.eye);
        // (ours, not #727's: keptswap=0|1, RX_VK_RT_KEPT_SWAP (default off): a level of detail the game swapped for another. The pairs drawn together while their spheres overlap are parts of one thing; a copy that something
        // stands in the place of, whose drawing began as the copy's stopped and was never drawn with it, is replaced: rt_kept_swap.h)
        if (S.remembered.empty()) S.codrawn.clear();
        static std::unordered_map<uint64_t, std::vector<uint64_t>> swap_grid;   // (cells of 20 m: the keys of the remembered copies with a sphere, made again every 4 frames)
        static uint64_t swap_grid_frame = 0;
        const auto cell_of = [](float v) { return static_cast<int64_t>(std::floor(v / 20.0f)); };
        const auto cell_key = [](int64_t x, int64_t y, int64_t z) { return mix(mix(mix(0x5ea9ull, static_cast<uint64_t>(x)), static_cast<uint64_t>(y)), static_cast<uint64_t>(z)); };
        if (swap_eval) {
            for (size_t i = 0; i < drawn_now.size(); i++)
                for (size_t j = i + 1; j < drawn_now.size(); j++)
                    if (kept_swap::overlap(drawn_now[i], drawn_now[j]) && !S.codrawn.has(drawn_now[i].key, drawn_now[j].key) && !S.codrawn.full()) S.codrawn.add(drawn_now[i].key, drawn_now[j].key), S.st_swap_pairs++;
            if (frame - swap_grid_frame >= 4 || swap_grid.empty()) {
                swap_grid.clear(), swap_grid_frame = frame;
                for (const auto& kv : S.remembered)
                    if (kv.second.sphere && kv.second.frames >= 8) swap_grid[cell_key(cell_of(kv.second.sc[0]), cell_of(kv.second.sc[1]), cell_of(kv.second.sc[2]))].push_back(kv.first);
            }
        }
        const bool check = frame % 16 == 0 || (persist && !persist_check);   // (ours, not #727's: a slot is looked at once in 16 frames, and then it is checked)
        const int64_t cost_rem0 = cost_on ? prof_now() : 0;   // (ours, not #727's)
        // (ours, not #727's: the kept set's bound. RX_VK_RT_KEEP_BOUND=<m>: a remembered model farther from the camera than that has no slot until it is near again; RX_VK_RT_KEEP_AGE=<frames>: one the
        // camera has not drawn for that long is let go of. Both 0 (off) by default, both only with the instance store)
        static const float keep_bound = static_cast<float>(std::max(env_int("RX_VK_RT_KEEP_BOUND", 0), 0));
        static const int keep_age = std::max(env_int("RX_VK_RT_KEEP_AGE", static_cast<int>(inst_limits().max_age)), 0);   // (the default is the store's bound; 0 off)
        uint32_t bound_sent = 0, bound_woken = 0, bound_aged = 0;
        // (ours, not #727's: with the store the loop is over the models that need a look this frame: those with no slot, the stored ones whose turn it is, the dormant once in 16 frames)
        std::vector<uint64_t> rem_work;
        size_t rem_i = 0;
        if (persist) T.remembered_work(frame, persist_check, rem_work);
        if (cost_on) S.cost.remembered_n += persist ? rem_work.size() : S.remembered.size();
        auto it = persist ? S.remembered.end() : S.remembered.begin();
        const auto next_work = [&] {
            while (rem_i < rem_work.size())
                if ((it = S.remembered.find(rem_work[rem_i++])) != S.remembered.end()) return;
            it = S.remembered.end();
        };
        const auto rem_next = [&] { persist ? next_work() : void(++it); };
        const auto rem_erase = [&] { persist ? (void)(S.remembered.erase(it), next_work()) : void(it = S.remembered.erase(it)); };
        if (persist) next_work();
        while (it != S.remembered.end()) {
            Remembered& r = it->second;
            if (!S.cloth_keys.empty() && S.cloth_keys.count(r.n.program) && !cloth_captured.count(cloth_cell(r.n.program, r.n.g, r.n.m))) S.st_cloth_rest_kept++;   // (ours, not #727's: a swaying draw with no capture of its own (too far, over the cap, its stage not ready, never captured): its rest shape stays a caster)
            else if (!S.cloth_keys.empty() && S.cloth_keys.count(r.n.program)) {   // (ours, not #727's: the swaying cloth has a capture at its place, kept or this frame's: its rest shape's copy goes, the capture is the caster)
                S.tot_cloth_copies++;
                if (persist && r.inst && r.inst != kDormant) T.release(r.inst - 1);
                rem_erase();
                continue;
            }
            if (swap_eval && r.sphere && r.seen != frame && r.frames >= 8) {   // (ours, not #727's: replaced by a level of detail: something stands in its place, began as it stopped, never drawn with it)
                const kept_swap::Entry ea{it->first, {r.sc[0], r.sc[1], r.sc[2]}, r.sr, r.seen, r.streak};
                bool replaced = false;
                kept_swap::Entry by{};
                uint64_t by_program = 0;
                int32_t by_tris = 0;
                for (int64_t dx = -1; dx <= 1 && !replaced; dx++)
                    for (int64_t dy = -1; dy <= 1 && !replaced; dy++)
                        for (int64_t dz = -1; dz <= 1 && !replaced; dz++) {
                            const auto cell = swap_grid.find(cell_key(cell_of(r.sc[0]) + dx, cell_of(r.sc[1]) + dy, cell_of(r.sc[2]) + dz));
                            if (cell == swap_grid.end()) continue;
                            for (const uint64_t kb : cell->second) {
                                const auto b = S.remembered.find(kb);
                                if (b == S.remembered.end() || kb == it->first || !b->second.sphere) continue;
                                const kept_swap::Entry eb{kb, {b->second.sc[0], b->second.sc[1], b->second.sc[2]}, b->second.sr, b->second.seen, b->second.streak};
                                if (kept_swap::replaces(eb, ea, S.codrawn)) {
                                    replaced = true, by = eb, by_program = b->second.n.program, by_tris = b->second.n.g.count / 3;
                                    break;
                                }
                            }
                        }
                if (replaced && swap_on && !swap_any && swap_min_pct > 0 && static_cast<int64_t>(by_tris) * 100 < static_cast<int64_t>(r.n.g.count / 3) * swap_min_pct) {   // (a coarser level of detail does not stand for the copy's shadow)
                    S.st_swap_coarser++, S.swap_coarser_by_program[r.n.program]++;
                    replaced = false;
                }
                if (replaced && !swap_on) {   // (the probe: say it, let nothing go)
                    static std::atomic<int> told{0};
                    if (told++ < 160)
                        logf("vk: rt scene swap probe: frame %llu: copy %016llx prog %016llx %d triangles vertex stream %llu bytes sphere (%.1f %.1f %.1f) r %.1f, last drawn %llu (a run since %llu), %.1f m from the camera then; WOULD be replaced by %016llx prog %016llx %d triangles sphere (%.1f %.1f %.1f) r %.1f, drawn since %llu, last %llu; centres %.1f m apart; "
                             "pairs known %zu%s",
                             (unsigned long long)frame, (unsigned long long)it->first, (unsigned long long)r.n.program, r.n.g.count / 3, (unsigned long long)r.n.g.vsize, r.sc[0], r.sc[1], r.sc[2], r.sr, (unsigned long long)r.seen, (unsigned long long)r.streak,
                             r.seen_d, (unsigned long long)by.key, (unsigned long long)by_program, by_tris, by.c[0], by.c[1], by.c[2], by.r, (unsigned long long)by.streak, (unsigned long long)by.seen, kept_swap::distance(ea, by),
                             S.codrawn.size(), S.codrawn.full() ? " (FULL)" : "");
                } else if (replaced) {
                    S.st_swap++, S.tot_swap++, S.swap_by_program[r.n.program]++;
                    if (persist && r.inst && r.inst != kDormant) T.release(r.inst - 1);
                    rem_erase();
                    continue;
                }
            }
            if (gone_on && r.sphere && r.seen != frame && r.frames >= 8) {   // (ours, not #727's: a copy the game has replaced: wholly in view, nearer than it was last drawn, drawn by no pass for a few frames)
                kept_gone::Copy kc;
                std::memcpy(kc.center, r.sc, sizeof kc.center);
                kc.radius = r.sr, kc.seen = r.seen, kc.cascade_seen = r.cseen, kc.seen_distance = r.seen_d, kc.cascade_known = r.cascade_known;
                const bool proof = kept_gone::proven_by_cascades(kgv, kc);
                if (kept_gone::superseded(kgv, kc) && !proof && S.static_keys.count(it->first)) {   // (no cascade proof, and the static shadow map holds a caster at this place: its shadow is its own, left alone)
                    S.st_gone_spared++;
                } else if (kept_gone::superseded(kgv, kc)) {
                    S.st_gone++, S.tot_gone++, S.st_gone_proof += proof, S.gone_by_program[r.n.program]++;
                    if (persist && r.inst && r.inst != kDormant) T.release(r.inst - 1);
                    rem_erase();
                    continue;
                }
            }
            if (S.log_frame)
                logf("vk: rt scene remembered: prog %016llx %u idx frames %u unseen %llu at %.2f %.2f %.2f", (unsigned long long)r.n.program,
                     r.n.g.count, r.frames, (unsigned long long)(frame - r.seen), r.n.m[3], r.n.m[7], r.n.m[11]);
            if (r.seen == frame) {
                rem_next();
                continue;
            }
            if (persist && (keep_bound > 0 || keep_age > 0) && r.frames >= 8 && !r.preload) {   // (ours, not #727's: the kept set's bound, RX_VK_RT_KEEP_BOUND and _KEEP_AGE)
                if (keep_age > 0 && frame - r.seen > static_cast<uint64_t>(keep_age)) {   // (not drawn for so long: let go of whole)
                    if (r.inst && r.inst != kDormant) T.release(r.inst - 1);
                    rem_erase();
                    bound_aged++;
                    continue;
                }
                if (keep_bound > 0 && S.cam.valid) {
                    float d = 0;
                    for (int i = 0; i < 3; i++) d += (r.n.m[i * 4 + 3] - S.cam.eye[i]) * (r.n.m[i * 4 + 3] - S.cam.eye[i]);
                    if (r.inst == kDormant && d > keep_bound * keep_bound * 0.81f) {   // (it wakes 10 % inside the bound: no flicker at it)
                        rem_next();
                        continue;
                    }
                    if (r.inst == kDormant) {
                        r.inst = 0;
                        bound_woken++;
                    } else if (d > keep_bound * keep_bound) {
                        if (r.inst) T.release(r.inst - 1);
                        r.inst = kDormant;
                        bound_sent++;
                        rem_next();
                        continue;
                    }
                }
            }
            if (persist && r.inst && r.inst != kDormant && !T.due(r.inst - 1, frame, persist_check)) {   // (ours, not #727's)
                rem_next();
                continue;
            }
            const Geo& g = r.n.g;
            const auto b = S.blas.find(g);
            bool gone = b == S.blas.end() || !b->second.as || !b->second.built || (r.frames < 8 && frame - r.seen > 2);
            if (!gone && check)
                gone = memory_written_since(guest_of(g.vbuf), g.vsize, b->second.gen) ||
                       memory_written_since(guest_of(g.ibuf), (uint64_t)g.count << g.itype, b->second.gen);
            if (gone) {
                if (r.inst) T.release(r.inst - 1);   // (ours, not #727's)
                rem_erase();
                continue;
            }
            if (r.frames >= 8 && (persist ? T.live() : 0) + instances.size() < 60000) {
                b->second.used = frame;   // (its bottom level is in use: not let go)
                const bool stored = persist && r.inst && r.inst != kDormant;   // (ours, not #727's: written again in its slot, its place found before)
                probe_store = persist;   // (ours, not #727's)
                const bool placing = stored || (placed.insert(it->first).second && near_first(g, r.n.m, true));
                probe_store = false;
                if (placing) {
                    if (persist && !stored) {
                        if (T.tick() < S.bound_hold || T.live_of(inst::kRemembered) >= inst_limits().max_slots + inst_limits().max_slots / 10) {   // (ours, not #727's: the bounds say no room now)
                            rem_next();
                            continue;
                        }
                        const uint32_t slot = T.alloc(it->first, inst::near_of(GeoHash{}(g), r.n.m), inst::kRemembered, &b->second, 60000, false);
                        if (slot == inst::kNoSlot) {
                            rem_next();
                            continue;
                        }
                        r.inst = slot + 1;
                    }
                    if (persist) put_slot = r.inst - 1;
                    Note c = r.n;
                    c.cascade = true;   // (placed as what only a cascade drew, and the camera has shown: a caster)
                    hit::Why why;
                    const hit::Region bits = cut_bits(c, frame, &why);
                    cost_age = static_cast<int64_t>(frame - r.seen);   // (ours, not #727's)
                    census_src = static_cast<int>(casters::kRemembered);   // (ours, not #727's)
                    place(c, c.m, b->second.address, b->second.mm != VK_NULL_HANDLE && b->second.cut, true, std::max<uint32_t>(b->second.gen, 1), bits, why);
                    cost_age = -1;
                    census_src = -3;
                    put_slot = inst::kNoSlot;
                    S.st_remembered++;
                }
            }
            rem_next();
        }
        if (persist)   // (ours, not #727's: those still with no slot are looked at next frame, those let go of for the bound once in 16)
            for (const uint64_t key : rem_work)
                if (const auto f = S.remembered.find(key); f != S.remembered.end() && !(f->second.inst && f->second.inst != kDormant))
                    (f->second.inst == kDormant ? T.dormant : T.pending).push_back(key);
        if (cost_on) S.cost.remembered += prof_now() - cost_rem0;   // (ours, not #727's)
        if (bound_sent || bound_woken || bound_aged) inst::note_dormant(bound_sent, bound_woken, bound_aged);   // (ours, not #727's)
        if (census_frame) {   // (ours, not #727's: the census's split of the static shadow map's casters, and the camera's static models that are not among them)
            std::unordered_set<uint64_t> static_geos;
            for (const Note& x : S.statics) static_geos.insert(GeoHash{}(x.g));
            for (const Note& x : S.statics) {
                if (x.skinned || x.terrain) continue;
                const uint64_t gh = GeoHash{}(x.g);
                uint64_t h = gh;
                for (int i = 0; i < 12; i++) h = mix(h, static_cast<uint64_t>(static_cast<int64_t>(std::llround(static_cast<double>(x.m[i]) * 1024.0))));   // (keep_static's key)
                const auto b = S.blas.find(x.g);
                const bool shown = b != S.blas.end() && b->second.shown;
                const auto mat = S.geo_material.find(gh);
                casters::note_static(shown ? (S.remembered.count(h) ? static_cast<int>(casters::kSamePlace) : static_cast<int>(casters::kOtherPlace)) : static_cast<int>(casters::kOtherGeo), static_cast<uint32_t>(x.g.count) / 3,
                                     mat != S.geo_material.end() && mat->second.slot != 0, x.c.format != 0);
            }
            uint64_t missing_place = 0, missing_geometry = 0;
            for (const auto& [h, r] : S.remembered) {
                missing_place += !S.static_keys.count(h);
                missing_geometry += !static_geos.count(GeoHash{}(r.n.g));
            }
            casters::note_camera_models(S.remembered.size(), missing_place, missing_geometry);
        }
        // (the skinned objects out of view: lanterns on their chains, a sign, a character standing by. Each drawn on 8 frames
        // or more stays where and as it was last drawn: its bottom level is ours and holds that pose. Let go of when its
        // place is in the camera's view, within 40 m, and the game has not drawn it for 3 frames (it is gone: picked up,
        // killed, walked off), when its bottom level is gone, or as the remembered models are. RX_VK_RT_REMEMBER_SKINNED=0:
        // only what is drawn this frame)
        static const bool keep_skins = env_int("RX_VK_RT_REMEMBER_SKINNED", 1) != 0;
        static const float identity[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (auto it = S.skin_notes.begin(); keep_skins && it != S.skin_notes.end();) {
            const auto f = S.skins.find(it->first);
            if (f == S.skins.end() || !f->second.as || !f->second.built) {
                it = S.skin_notes.erase(it);
                continue;
            }
            Blas& b = f->second;
            if (b.drawn == frame || b.seen < 8) {
                ++it;
                continue;
            }
            bool gone = false;
            if (S.cam.valid && frame - b.drawn > 2) {
                const float* v = S.cam.vp;
                const float x = v[0] * b.anchor[0] + v[1] * b.anchor[1] + v[2] * b.anchor[2] + v[3];
                const float y = v[4] * b.anchor[0] + v[5] * b.anchor[1] + v[6] * b.anchor[2] + v[7];
                const float w = v[12] * b.anchor[0] + v[13] * b.anchor[1] + v[14] * b.anchor[2] + v[15];
                float d = 0;
                for (int i = 0; i < 3; i++) d += (b.anchor[i] - S.cam.eye[i]) * (b.anchor[i] - S.cam.eye[i]);
                gone = w > 0.3f && std::fabs(x) < 0.85f * w && std::fabs(y) < 0.85f * w && d < 40.0f * 40.0f;
            }
            // (another object of its geometry drawn this frame within 0.5 m: the same one, drawn by another pass with a pose a
            // little other than the one it was matched by. Not placed twice)
            if (!gone) {
                const auto keys = S.skin_keys.find(GeoHash{}(it->second.g));
                for (size_t i = 0; keys != S.skin_keys.end() && i < keys->second.size() && !gone; i++) {
                    const auto o = keys->second[i] != it->first ? S.skins.find(keys->second[i]) : S.skins.end();
                    if (o == S.skins.end() || o->second.drawn != frame) continue;
                    float d = 0;
                    for (int j = 0; j < 3; j++) d += (o->second.anchor[j] - b.anchor[j]) * (o->second.anchor[j] - b.anchor[j]);
                    gone = d < 0.5f * 0.5f;
                }
            }
            if (gone) {
                b.seen = 0;
                it = S.skin_notes.erase(it);
                continue;
            }
            if (instances.size() < 60000) {
                b.used = frame;   // (in use: not let go)
                hit::Why why;
                const hit::Region bits = cut_bits(it->second, frame, &why);
                place(it->second, identity, b.address, false, false, UINT32_MAX, bits, why);
                S.st_skin_kept++;
                if (S.log_frame)
                    logf("vk: rt scene skin object: kept prog %016llx %u idx key %016llx seen %u unseen %llu at %.2f %.2f %.2f",
                         (unsigned long long)it->second.program, it->second.g.count, (unsigned long long)it->first, b.seen,
                         (unsigned long long)(frame - b.drawn), b.anchor[0], b.anchor[1], b.anchor[2]);
            }
            ++it;
        }
    }
    make_materials(S, cmd);
    if (!S.mean_jobs.empty() && S.materials && make_mean(S)) {
        const size_t n = std::min<size_t>(S.mean_jobs.size(), 64);   // (a frame's most: an area's first frames spread them)
        std::vector<VkImageView> views(n, VK_NULL_HANDLE);
        for (size_t i = 0; i < n; i++) {   // (before anything is recorded: a texture uploaded here goes to the upload commands)
            const MeanJob& j = S.mean_jobs[i];
            if (j.array && !S.mean_array) continue;
            if (Texture* t = texture_get(&j.tex, true))
                views[i] = texture_view(t, &j.tex, j.has_view ? &j.view : nullptr, j.array ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
                                        ViewUse::Sample);
        }
        full_barrier(cmd, "barrier (rt scene: before the materials)");
        for (size_t i = 0; i < n; i++) {
            const MeanJob& j = S.mean_jobs[i];
            if (!views[i]) continue;   // (its texture is gone: the record stays grey)
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, j.array ? S.mean_array : S.mean);
            S.st_mat[6]++;
            const VkDescriptorImageInfo ii{S.mips, views[i], VK_IMAGE_LAYOUT_GENERAL};
            // (both blocks: a tinted record marks its emission's record as its program's own light, see rt_scene_mean.comp)
            const VkDescriptorBufferInfo bi{S.materials, 0, (uint64_t)kMaterials * 32};
            VkWriteDescriptorSet w[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            w[0].dstBinding = 0, w[0].descriptorCount = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[0].pImageInfo = &ii;
            w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[1].pBufferInfo = &bi;
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.mean_layout, 0, 2, w);
            const bool tinted = j.tint[0] != 1.0f || j.tint[1] != 1.0f || j.tint[2] != 1.0f;
            const struct { uint32_t slot, pad[3]; float tint[4]; } pc{j.slot, {}, {j.tint[0], j.tint[1], j.tint[2], tinted ? 2.0f : 1.0f}};
            vkCmdPushConstants(cmd, S.mean_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        S.mean_jobs.erase(S.mean_jobs.begin(), S.mean_jobs.begin() + n);
        descriptors_disturbed();
    }
    if (!S.emission_jobs.empty() && S.materials && make_mean(S) && make_emission(S)) {
        const size_t n = std::min<size_t>(S.emission_jobs.size(), 64);
        std::vector<VkImageView> views(n, VK_NULL_HANDLE);
        for (size_t i = 0; i < n; i++) {
            const EmissionJob& j = S.emission_jobs[i];
            if (Texture* t = texture_get(&j.tex, true))
                views[i] = texture_view(t, &j.tex, j.has_view ? &j.view : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample);
        }
        full_barrier(cmd, "barrier (rt scene: before the emissions)");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.emission);
        for (size_t i = 0; i < n; i++) {
            const EmissionJob& j = S.emission_jobs[i];
            if (!views[i]) continue;   // (its mask is gone: the record stays as it was)
            S.st_emission++;
            const VkDescriptorImageInfo ii{S.mips, views[i], VK_IMAGE_LAYOUT_GENERAL};
            const VkDescriptorBufferInfo bi{S.materials, 0, (uint64_t)kMaterials * 32};
            VkWriteDescriptorSet w[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            w[0].dstBinding = 0, w[0].descriptorCount = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[0].pImageInfo = &ii;
            w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[1].pBufferInfo = &bi;
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.emission_layout, 0, 2, w);
            uint32_t pc[8]{j.slot, 0, 0, 0};
            std::memcpy(pc + 4, j.scale, 16);
            vkCmdPushConstants(cmd, S.emission_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        S.emission_jobs.erase(S.emission_jobs.begin(), S.emission_jobs.begin() + n);
        descriptors_disturbed();
    }
    if (!S.sprite_jobs.empty() && S.materials && make_mean(S) && make_flame_emit(S)) {   // (ours, not #727's: the flip-book flame sprites' records, evaluated this frame; one dispatch of one invocation each)
        full_barrier(cmd, "barrier (rt scene: before the flame sprites' emission)");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.flame_emit);
        for (const State::SpriteGpuJob& j : S.sprite_jobs) {
            Texture* t = texture_get(&j.tex, true);
            const VkImageView view = t ? texture_view(t, &j.tex, j.has_view ? &j.view : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample) : VK_NULL_HANDLE;
            if (!view) continue;   // (its texture is gone: the record stays as it was)
            const VkDescriptorImageInfo ii{S.mips, view, VK_IMAGE_LAYOUT_GENERAL};
            const VkDescriptorBufferInfo bi{S.materials, 0, static_cast<uint64_t>(kMaterials) * 32};
            VkWriteDescriptorSet w[2]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            w[0].dstBinding = 0, w[0].descriptorCount = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[0].pImageInfo = &ii;
            w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[1].pBufferInfo = &bi;
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.flame_emit_layout, 0, 2, w);
            vkCmdPushConstants(cmd, S.flame_emit_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j.push, j.push);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        S.sprite_jobs.clear();
        descriptors_disturbed();
    }
    if (!S.emission_direct.empty() && S.materials) {   // (ours, not #727's: the window slots' records, written whole: rgb the bound, alpha 3 or 0)
        full_barrier(cmd, "barrier (rt scene: before the windows' emission records)");
        for (const auto& r : S.emission_direct) vkCmdUpdateBuffer(cmd, S.materials, static_cast<uint64_t>(kMaterials + r.first) * 16, 16, r.second.data());
        S.emission_direct.clear();
        full_barrier(cmd, "barrier (rt scene: the windows' emission records)");
    }
    if (!S.ground_jobs.empty() && S.materials && make_mean(S) && make_ground(S)) {
        const size_t n = std::min<size_t>(S.ground_jobs.size(), 64);
        std::vector<VkImageView> views(2 * n, VK_NULL_HANDLE);
        for (size_t i = 0; i < n; i++) {
            GroundJob& j = S.ground_jobs[i];
            Texture* a = texture_get(&j.albedo, true);
            Texture* m = texture_get(&j.map, true);
            if (!a || !m) continue;
            views[2 * i] = texture_view(a, &j.albedo, j.albedo_has_view ? &j.albedo_view : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
            views[2 * i + 1] = texture_view(m, &j.map, j.map_has_view ? &j.map_view : nullptr, VK_IMAGE_VIEW_TYPE_2D_ARRAY, ViewUse::Sample);
        }
        full_barrier(cmd, "barrier (rt scene: before the ground's materials)");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.ground);
        for (size_t i = 0; i < n; i++) {
            const GroundJob& j = S.ground_jobs[i];
            if (!views[2 * i] || !views[2 * i + 1]) continue;   // (a texture is gone: the record stays grey)
            S.st_mat[6]++;
            const VkDescriptorImageInfo ii[2]{{S.mips, views[2 * i], VK_IMAGE_LAYOUT_GENERAL}, {S.mips, views[2 * i + 1], VK_IMAGE_LAYOUT_GENERAL}};
            const VkDescriptorBufferInfo bi{S.materials, 0, (uint64_t)kMaterials * 16};
            VkWriteDescriptorSet w[3]{{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
            w[0].dstBinding = 0, w[0].descriptorCount = 1, w[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[0].pImageInfo = &ii[0];
            w[1].dstBinding = 1, w[1].descriptorCount = 1, w[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[1].pBufferInfo = &bi;
            w[2].dstBinding = 2, w[2].descriptorCount = 1, w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[2].pImageInfo = &ii[1];
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.ground_layout, 0, 3, w);
            uint32_t pc[32];
            pc[0] = j.slot;
            std::memcpy(pc + 1, j.table, sizeof j.table);
            vkCmdPushConstants(cmd, S.ground_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            vkCmdDispatch(cmd, 1, 1, 1);
        }
        S.ground_jobs.erase(S.ground_jobs.begin(), S.ground_jobs.begin() + n);
        descriptors_disturbed();
    }
    // (RX_VK_RT_MESH_TEST=<program key, hex>:<mask>, a test: that mesh program's instances under a mask of their own)
    static const uint64_t mesh_test_key = getenv("RX_VK_RT_MESH_TEST") ? strtoull(getenv("RX_VK_RT_MESH_TEST"), nullptr, 16) : 0;
    static const int mesh_test_mask = getenv("RX_VK_RT_MESH_TEST") && strchr(getenv("RX_VK_RT_MESH_TEST"), ':') ? (int)strtol(strchr(getenv("RX_VK_RT_MESH_TEST"), ':') + 1, nullptr, 0) : 0x80;
    // (the static shadow map's mesh draws: built once their count is read back, then kept like a draw of a frame before)
    std::vector<MeshDraw> pooled;
    if (!S.static_mesh_keys.empty()) invalidate_mapped(S.mesh_counts_memory, kMeshSlots * kMeshSlotWords * 4);
    for (const uint64_t key : S.static_mesh_keys) {
        const auto it = S.meshes.find(key);
        if (it == S.meshes.end()) continue;
        MeshEntry& e = it->second;
        MeshDraw md{key, 0, e.cap, e.cards, 0, e.b.as && e.b.built};
        if (!md.kept) {
            if (frame < e.captured + 4) continue;   // (its slot is not read back yet)
            const uint32_t* slot = S.mesh_counts_map + (size_t)e.slot * kMeshSlotWords;
            const uint32_t tris = slot[126];
            static std::atomic<int> told{0};
            if (frame == e.captured + 4 && told++ < 80)
                logf("vk: rt scene: a static mesh draw's slot: program %016llx, %u corners in its records, taken %u triangles at %u (states at %u), cards %d, the pool at %u of %llu",
                     (unsigned long long)e.program, slot[0], tris, slot[124], slot[125], (int)e.cards, slot[123], (unsigned long long)S.pool_bytes);
            if (!tris || (uint64_t)slot[125] + tris * 8ull > S.pool_bytes) continue;   // (nothing drawn, or no room in the pool)
            e.cap = md.cap = tris * 3;
            md.vertices = S.pool_address + slot[124], md.states = S.pool_address + slot[125];
        }
        pooled.push_back(md);
    }
    // (the falling leaves captured the frame before: their quads' micromaps first, once each, then placed with the frame's)
    static const uint32_t leaf_level = (uint32_t)std::clamp(env_int("RX_VK_RT_LEAF_CUT_LEVEL", 5), 3, 5);
    if (!S.leaf_now.empty()) {
        if (S.leaf_index && !S.leaf_index_filled) {
            vkCmdFillBuffer(cmd, S.leaf_index, 0, kLeafIndexBytes, 0x00010000u);   // (16-bit 0, 1, 0, 1 ...)
            S.leaf_index_filled = true;
        }
        const uint32_t words = (1u << (2 * leaf_level)) / 32;
        for (auto& [key, lc] : S.leaf_cuts) {
            if (lc.built || frame < lc.retry || lc.prims != 2 || !make_omm(S) || !S.cut || !S.repeat) continue;
            lc.retry = frame + 120;
            // (its data and its triangle array each at a multiple of 256 bytes, VUID-vkCmdBuildMicromapsEXT-pInfos-07515: the
            // states from an aligned start, the array after them at the next multiple, the whole rounded up)
            const auto align256 = [](uint64_t x) { return (x + 255) & ~255ull; };
            const uint64_t ostart = align256(S.omm_arena_used), states = align256((uint64_t)lc.prims * words * 4);
            const uint64_t bytes = align256(states + (uint64_t)lc.prims * 8);
            if (S.omm_arena_address % 256) continue;
            const uint32_t unit = lc.itype == 2 ? 4 : 2;
            const uint64_t ua0 = guest_address(lc.c.buf, lc.c.size), ia = guest_address(lc.ibuf, (uint64_t)lc.prims * 3 * unit);
            nvn_tex nt;
            nvn_view nv;
            bool has_view = false;
            VkImageView view = VK_NULL_HANDLE;
            if (ua0 && ia && texture_of((int)(lc.c.tex & 0xFFFFF), &nt, &nv, &has_view))
                if (Texture* t = texture_get(&nt, true)) view = texture_view(t, &nt, has_view ? &nv : nullptr, VK_IMAGE_VIEW_TYPE_2D, ViewUse::Sample);
            if (!view || ostart + bytes > S.omm_arena_bytes) continue;
            VkMicromapUsageEXT usage{lc.prims, leaf_level, VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT};
            VkMicromapBuildInfoEXT mb{VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT};
            mb.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT, mb.flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT;
            mb.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT, mb.usageCountsCount = 1, mb.pUsageCounts = &usage;
            if (!lc.mm) {
                VkMicromapBuildSizesInfoEXT ms{VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
                mm_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &mb, &ms);
                lc.scratch = (ms.buildScratchSize + 255) & ~255ull;
                VkMicromapCreateInfoEXT mc{VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT};
                mc.size = ms.micromapSize, mc.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
                if (lc.scratch > S.omm_scratch_bytes ||
                    !create_device_buffer(std::max<uint64_t>(ms.micromapSize, 256), VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                          lc.buffer, lc.memory)) {
                    lc.buffer = VK_NULL_HANDLE, lc.retry = frame + 600;
                    continue;
                }
                mc.buffer = lc.buffer;
                if (mm_create(dev.device, &mc, nullptr, &lc.mm) != VK_SUCCESS) {
                    destroy_buffer(lc.buffer, lc.memory);
                    lc.mm = VK_NULL_HANDLE, lc.buffer = VK_NULL_HANDLE, lc.retry = frame + 600;
                    continue;
                }
            }
            if (omm_scratch_used + lc.scratch > S.omm_scratch_bytes) continue;
            CutJob j{};
            const uint64_t ua = ua0 + lc.c.offset;
            j.push.vertices = ua & ~3ull, j.push.vskew = (uint32_t)(ua & 3), j.push.indices = ia & ~3ull, j.push.iskew = (uint32_t)(ia & 3);
            j.push.data = S.omm_arena_address + ostart, j.push.triangles = j.push.data + states;
            if (j.push.data % 256 || j.push.triangles % 256) continue;   // (the CPU's last look before the build is recorded)
            std::memcpy(j.push.m, lc.c.m, sizeof j.push.m);
            j.push.threshold = lc.c.threshold, j.push.stride = lc.c.stride;
            j.push.vbytes = (uint32_t)std::min<uint64_t>(lc.c.size - lc.c.offset + j.push.vskew, UINT32_MAX);
            j.push.base_vertex = lc.base_vertex, j.push.count = lc.prims, j.push.format = lc.c.format;
            j.push.level = leaf_level, j.push.wide = lc.itype == 2;
            j.view = view;
            cut_jobs.push_back(j);
            mb.dstMicromap = lc.mm;
            mb.data.deviceAddress = j.push.data;
            mb.triangleArray.deviceAddress = j.push.triangles, mb.triangleArrayStride = 8;
            mb.scratchData.deviceAddress = S.omm_scratch_address + omm_scratch_used;
            micromaps.push_back(mb);
            micromap_usage.push_back(usage);
            S.omm_arena_used = ostart + bytes, omm_scratch_used += lc.scratch;
            lc.built = true;
            static std::atomic<int> told{0};
            if (told++ < 8)
                logf("vk: rt scene: a falling leaf's quad cut by its texture's alpha (texture #%u, coordinates format %#x, level %u; data %#llx, "
                     "triangles %#llx)", lc.c.tex & 0xFFFFF, lc.c.format, leaf_level, (unsigned long long)j.push.data, (unsigned long long)j.push.triangles);
        }
        S.mesh_draws.insert(S.mesh_draws.end(), S.leaf_now.begin(), S.leaf_now.end());
        S.leaf_now.clear();
    }
    const size_t frame_draws = S.mesh_draws.size();
    // (ours, not #727's: a mesh draw's instance told or left out, as the others', vk_rt_scene_big.h; true: left out)
    const auto mesh_big = [&](const MeshDraw& md, const MeshEntry& e, VkAccelerationStructureInstanceKHR& in) {
        if (!big::active()) return false;
        big::Placed bp;
        bp.key = md.key, bp.program = e.program, bp.mask = in.mask, bp.tris = md.cap / 3, bp.mesh = true, bp.cascade = e.cascade, bp.kept = md.kept;
        const big::Verdict verdict = big::place(bp);
        return verdict == big::Verdict::kLeft;
    };
    for (size_t mi = 0; mi < frame_draws + pooled.size(); mi++) {   // (the frame's mesh draws: their triangles are in the mesh arena already)
        const MeshDraw& md = mi < frame_draws ? S.mesh_draws[mi] : pooled[mi - frame_draws];
        MeshEntry& e = S.meshes[md.key];
        Blas& b = e.b;
        b.used = frame;
        if (md.kept) {
            if (!b.as || !b.built) continue;
            VkAccelerationStructureInstanceKHR in{};
            in.transform.matrix[0][0] = in.transform.matrix[1][1] = in.transform.matrix[2][2] = 1.0f;
            // (a cascade's foliage is the world out of view, never a shadow blocker: a caster a reflection may show)
            // (the scene's: cards, or the solid world (the tree house's trunk, rocks). A cascade's: its cards, or solid casters)
            in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (e.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : e.cards ? kFoliage : kOpaque;   // (ours: a falling leaf also holds kCascade, the sun's near mask has that bit: vk_rt.h)
            // (RX_VK_RT_XFB_MASK=<mask>, a test: the draws captured by transform feedback under a mask of their own)
            static const int xfb_mask = env_int("RX_VK_RT_XFB_MASK", 0);
            if (xfb_mask && e.xfb) in.mask = (uint8_t)xfb_mask;
            in.instanceCustomIndex = e.material;
            in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                       (e.alpha ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR) |
                       (e.ccw ? 0 : VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR);
            in.accelerationStructureReference = b.address;
            if (mesh_big(md, e, in)) continue;   // (ours, not #727's)
            instances.push_back(in);
            if (casters::wanted()) casters::note_mesh(inst_base + static_cast<uint32_t>(instances.size() - 1), e.cascade ? (e.cards ? casters::kCascadeCards : casters::kCascadeSolidMesh) : -1, md.cap / 3, in.mask, e.program);   // (ours, not #727's)
            hit::place(inst_base + static_cast<uint32_t>(instances.size() - 1), e.alpha);   // (inst_base: ours, not #727's)
            hit::tally(in.mask, e.alpha, e.alpha_why);
            if (hrec::wanted()) hrec::mesh(inst_base + static_cast<uint32_t>(instances.size() - 1), md.key);   // (ours, not #727's: the card draw's kept coordinates, vk_rt_hitmesh.h)
            if (mesh_test_key && e.program == mesh_test_key) in.mask = (uint8_t)mesh_test_mask;
            if (debug_mode()) S.placed_now.push_back({e.program, (int32_t)md.cap, in.mask, 'g', {}});
            S.st_foliage++;
            continue;
        }
        if (frame < b.retry || md.cap != e.cap || md.cards != e.cards) continue;
        const uint32_t prims = md.cap / 3;
        Build k{};
        k.b = nullptr;
        // (a falling leaf's: its quad's micromap, built before, each triangle pointing at its quad's own (leaf_index))
        const auto lc = e.leaf && e.leaf_cut ? S.leaf_cuts.find(e.leaf_cut) : S.leaf_cuts.end();
        const bool leaf_omm = lc != S.leaf_cuts.end() && lc->second.built && lc->second.mm && S.leaf_index_filled && prims <= kLeafIndexBytes / 2;
        if (e.leaf && leaf_omm != e.leaf_omm) drop_blas(S, b), e.leaf_omm = leaf_omm;
        if (leaf_omm) {
            k.usage = {prims, leaf_level, VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT};
            k.cards = true;
            k.omm = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT};
            k.omm.indexType = VK_INDEX_TYPE_UINT16, k.omm.indexBuffer.deviceAddress = S.leaf_index_address, k.omm.indexStride = 2;
            k.omm.usageCountsCount = 1, k.omm.pUsageCounts = &k.usage, k.omm.micromap = lc->second.mm;
        }
        if (md.cards && !e.alpha) {   // (its micromap: made for that many triangles once, built again each frame from this frame's states)
            k.usage = {prims, mesh_omm_level(), VK_OPACITY_MICROMAP_FORMAT_2_STATE_EXT};
            VkMicromapBuildInfoEXT mb{VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT};
            mb.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT, mb.flags = VK_BUILD_MICROMAP_PREFER_FAST_BUILD_BIT_EXT;
            mb.mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT, mb.usageCountsCount = 1, mb.pUsageCounts = &k.usage;
            if (!e.mm) {
                VkMicromapBuildSizesInfoEXT ms{VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
                mm_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &mb, &ms);
                e.mm_scratch = (ms.buildScratchSize + 255) & ~255ull;
                VkMicromapCreateInfoEXT mc{VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT};
                mc.size = ms.micromapSize, mc.type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT;
                if (!create_device_buffer(std::max<uint64_t>(ms.micromapSize, 256), VK_BUFFER_USAGE_MICROMAP_STORAGE_BIT_EXT |
                                                                                             VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                          e.mm_buffer, e.mm_memory)) {
                    e.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                    continue;
                }
                mc.buffer = e.mm_buffer;
                if (mm_create(dev.device, &mc, nullptr, &e.mm) != VK_SUCCESS) {
                    destroy_buffer(e.mm_buffer, e.mm_memory);
                    e.mm = VK_NULL_HANDLE, e.mm_buffer = VK_NULL_HANDLE, b.retry = frame + 600;
                    continue;
                }
            }
            if (omm_scratch_used + e.mm_scratch > S.omm_scratch_bytes) {
                waiting++;
                continue;
            }
            mb.dstMicromap = e.mm;
            mb.data.deviceAddress = md.states ? md.states : S.omm_arena_address + md.omm;
            mb.triangleArray.deviceAddress = mb.data.deviceAddress + (uint64_t)prims * ((1u << (2 * mesh_omm_level())) / 32) * 4;
            mb.triangleArrayStride = 8;
            mb.scratchData.deviceAddress = S.omm_scratch_address + omm_scratch_used;
            omm_scratch_used += e.mm_scratch;
            micromaps.push_back(mb);
            micromap_usage.push_back(k.usage);
            k.cards = true;
            k.omm = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT};
            k.omm.indexType = VK_INDEX_TYPE_NONE_KHR, k.omm.usageCountsCount = 1, k.omm.pUsageCounts = &k.usage, k.omm.micromap = e.mm;
        }
        k.geo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        k.geo.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        k.geo.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        auto& t = k.geo.geometry.triangles;
        t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, t.vertexStride = 12, t.maxVertex = md.cap - 1;
        t.indexType = VK_INDEX_TYPE_NONE_KHR;
        if (k.cards) t.pNext = &k.omm;   // (for the size's query here; set again where the builds are recorded)
        k.info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        k.info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        k.info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR | data_access();
        k.info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        k.info.geometryCount = 1, k.info.pGeometries = &k.geo;
        if (!b.as) {
            VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            as_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &k.info, &prims, &sz);
            b.scratch = (sz.buildScratchSize + scratch_align - 1) / scratch_align * scratch_align;
            if (b.scratch > S.scratch_bytes ||
                !make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, sz.accelerationStructureSize, b.as, b.buffer, b.memory, &b.address)) {
                b.retry = frame + 600;
                continue;
            }
            b.bytes = sz.accelerationStructureSize;
            S.blas_bytes += b.bytes;
        }
        if (scratch_used + b.scratch > S.scratch_bytes) {
            waiting++;
            continue;
        }
        t.vertexData.deviceAddress = md.vertices ? md.vertices : S.mesh_arena_address + md.offset;
        k.info.dstAccelerationStructure = b.as;
        k.info.scratchData.deviceAddress = S.scratch_address + scratch_used;
        k.range.primitiveCount = prims;
        scratch_used += b.scratch;
        builds.push_back(k);
        b.built = frame;
        if (e.has_note) {   // (ours, not #727's: a swaying cloth draw taken by transform feedback: its bottom level is the captured triangles, in world space, in the rest shape's triangle order; placed as its rest shape's note is)
            static const float world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            hit::Why why;
            const hit::Region bits = cut_bits(e.note, frame, &why);
            census_src = e.cloth_cascade ? static_cast<int>(casters::kCascadeDraw) : -1;
            const uint32_t row_now = inst_base + static_cast<uint32_t>(instances.size());
            place(e.note, world, b.address, false, e.cloth_cascade, 0, bits, why);
            if (casters::wanted()) casters::mark_captured(row_now, e.note.mask != kCutout ? 0 : bits ? 1 : 2);   // (the probe says it, and whether the note was solid, a cut-out with bits or without)
            census_src = -3;
            S.st_foliage++;
            continue;
        }
        VkAccelerationStructureInstanceKHR in{};
        in.transform.matrix[0][0] = in.transform.matrix[1][1] = in.transform.matrix[2][2] = 1.0f;
        // (a falling leaf: the sun's rays alone)
        in.mask = e.leaf ? kBlocker | kCascade : e.cascade ? (md.cards ? kCascade | kCaster : cascut_blocks(e) ? kBlocker : kCaster) : md.cards ? kFoliage : kOpaque;   // (ours: as above)
        // (RX_VK_RT_XFB_MASK=<mask>, a test: the draws captured by transform feedback under a mask of their own)
        static const int xfb_mask = env_int("RX_VK_RT_XFB_MASK", 0);
        if (xfb_mask && e.xfb) in.mask = (uint8_t)xfb_mask;
        in.instanceCustomIndex = e.material;
        in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                   (e.alpha ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR) |
                   (e.ccw ? 0 : VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR);
        in.accelerationStructureReference = b.address;
        if (mesh_big(md, e, in)) continue;   // (ours, not #727's)
        instances.push_back(in);
        if (casters::wanted()) casters::note_mesh(inst_base + static_cast<uint32_t>(instances.size() - 1), e.cascade ? (md.cards ? casters::kCascadeCards : casters::kCascadeSolidMesh) : -1, md.cap / 3, in.mask, e.program);   // (ours, not #727's)
        hit::place(inst_base + static_cast<uint32_t>(instances.size() - 1), e.alpha);   // (inst_base: ours, not #727's)
        hit::tally(in.mask, e.alpha, e.alpha_why);
        if (hrec::wanted()) hrec::mesh(inst_base + static_cast<uint32_t>(instances.size() - 1), md.key);   // (ours, not #727's: the card draw's kept coordinates, vk_rt_hitmesh.h)
        if (mesh_test_key && e.program == mesh_test_key) in.mask = (uint8_t)mesh_test_mask;
        if (debug_mode()) S.placed_now.push_back({e.program, (int32_t)md.cap, in.mask, 'g', {}});
        S.st_foliage++;
    }
    {   // (ours, not #727's: clothkeep=0|1, RX_VK_RT_CLOTH_KEEP=<frames> (3600; 0 off): a swaying draw is captured only while the camera's passes issue it; unseen, its last captured shape stays a caster, and is replaced by the next capture)
        if (cloth_keep_frames() && !S.cloth_mesh_keys.empty()) {
            const cost::Span cost_keep(S.cost.cloth_keep, cost_on);
            std::unordered_set<uint64_t> issued;
            for (size_t mi = 0; mi < frame_draws; mi++) issued.insert(S.mesh_draws[mi].key);
            std::vector<cloth_keep::Rec> recs;
            for (const uint64_t key : S.cloth_mesh_keys)
                if (const auto found = S.meshes.find(key); found != S.meshes.end() && found->second.has_note)
                    recs.push_back({key, found->second.slot, found->second.cloth_used, found->second.cloth_shape, found->second.b.as != VK_NULL_HANDLE && found->second.b.built != 0});
            std::vector<uint64_t> standing;
            cloth_keep::select_kept(recs, issued, frame, cloth_keep_frames(), standing);
            for (const uint64_t key : standing) {
                MeshEntry& e = S.meshes[key];
                static const float world[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
                hit::Why why;
                const hit::Region bits = cut_bits(e.note, frame, &why);
                census_src = e.cloth_cascade ? static_cast<int>(casters::kCascadeDraw) : -1;
                const uint32_t kept_row = inst_base + static_cast<uint32_t>(instances.size());
                place(e.note, world, e.b.address, false, e.cloth_cascade, 0, bits, why);
                if (casters::wanted()) casters::mark_captured(kept_row, 3);
                census_src = -3;
                S.st_cloth_kept++, S.tot_cloth_kept++;
            }
        }
    }
    if (!skin_jobs.empty()) {
        full_barrier(cmd, "barrier (rt scene: before the skinning)");   // (the game's vertex streams and palettes, as this frame has them)
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.skin);
        for (const SkinPush& sp : skin_jobs) {
            vkCmdPushConstants(cmd, S.skin_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof sp, &sp);
            vkCmdDispatch(cmd, (sp.count + 63) / 64, 1, 1);
        }
        descriptors_disturbed();   // (the push constants are ours now: the next dispatch pushes all of its own again)
        S.st_skins += skin_jobs.size(), S.st_skin_tris += skin_tris;
    }
    if (!terrain_jobs.empty()) {
        full_barrier(cmd, "barrier (rt scene: before the terrain)");
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.terrain);
        for (const TerrainJob& j : terrain_jobs) {
            const VkDescriptorImageInfo ii{S.linear, j.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.terrain_layout, 0, 1, &w);
            vkCmdPushConstants(cmd, S.terrain_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j.push, &j.push);
            vkCmdDispatch(cmd, (j.push.count + 63) / 64, 1, 1);
        }
        descriptors_disturbed();
        S.st_terrain += terrain_jobs.size(), S.st_terrain_tris += terrain_tris;
    }
    if ((scene_alpha() && holes::wanted())) holes::bake(cmd);   // (ours, not #727's: the patches' holes as bits, from the vertices just written)
    if (!cut_jobs.empty()) {
        full_barrier(cmd, "barrier (rt scene: before the cutouts' opacity)");   // (the game's vertex streams as this frame has them)
        for (const CutJob& j : cut_jobs) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, j.holes ? S.holes : S.cut);
            const VkDescriptorImageInfo ii{j.holes ? S.point : S.repeat, j.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstBinding = 0, w.descriptorCount = 1, w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w.pImageInfo = &ii;
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.cut_layout, 0, 1, &w);
            vkCmdPushConstants(cmd, S.cut_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof j.push, &j.push);
            vkCmdDispatch(cmd, (j.push.count + 63) / 64, 1, 1);
        }
        descriptors_disturbed();
    }
    if (!builds.empty()) {
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR> infos(builds.size());
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> ranges(builds.size());
        for (size_t i = 0; i < builds.size(); i++) {
            builds[i].info.pGeometries = &builds[i].geo;   // (the vector's elements moved while it grew)
            if (builds[i].cards) {
                builds[i].omm.pUsageCounts = &builds[i].usage;
                builds[i].geo.geometry.triangles.pNext = &builds[i].omm;
            }
            infos[i] = builds[i].info, ranges[i] = &builds[i].range;
            if (!builds[i].b) continue;   // (a skinned draw's: counted with the skinning)
            Blas& b = *builds[i].b;
            if (b.built) b.rebuilds++, S.st_rebuilt++;
            else S.st_built++;
            b.built = frame, b.gen = gen;
            if (builds[i].compactable) {   // (ours, not #727's: blascompact: a build with the flag registers the structure, or restarts its entry: what was pending is void)
                if (b.cid) {
                    bool was = false;
                    const blas_compact::Cancel c = S.compactor.rebuilt(b.cid, frame, &was);
                    if (c.discard_destination) compact_discard_destination(S, b.cid);
                } else if (S.compactor.enabled()) {
                    b.cid = S.compactor.add(b.bytes, frame);
                    if (b.cid) S.compact_blas[b.cid] = &b;
                }
            }
        }
        if (!micromaps.empty()) {
            for (size_t i = 0; i < micromaps.size(); i++) micromaps[i].pUsageCounts = &micromap_usage[i];
            full_barrier(cmd, "barrier (rt scene: before the micromaps)");
            ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (the build records into cmd itself, not through vk_work.h: what this thread recorded reaches cmd first)
            mm_build(cmd, (uint32_t)micromaps.size(), micromaps.data());
            note_work();
        }
        full_barrier(cmd, "barrier (rt scene: before the bottom levels)");   // (the mirrors' syncs, the game's own writes of its buffers)
        ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (the build records into cmd itself, not through vk_work.h: what this thread recorded reaches cmd first)
        as_build(cmd, (uint32_t)infos.size(), infos.data(), ranges.data());
        note_work();
        S.st_tris += tris;
    }
    compact_step(S, cmd, frame);   // (ours, not #727's: blascompact=1)
    S.st_waiting += waiting;
    S.st_notes += S.notes.size();
    for (int i = 0; i < R_COUNT; i++) S.st_reasons[i] += S.reasons[i];
    if (persist && hrec::wanted()) {   // (ours, not #727's: the stored instances' records looked after on their turn, one in 4 frames, inside the 8 a bindless slot lives; all of them with check)
        for (uint32_t s = 0; s < T.high_water(); s++)
            if (T.kind(s) != inst::kFree && (persist_check || (s & 3) == (frame & 3)) && !hrec::keep_row(s, frame)) T.make_urgent(s);
    }
    if (persist) T.settle();   // (ours, not #727's: what the camera's draws hid and no longer hide shows again, in this frame's rows)
    if (persist_check) inst_check(S, frame, own_now, near_dedupe);   // (ours, not #727's)
    const uint32_t dyn = static_cast<uint32_t>(instances.size());   // (ours, not #727's: the instances placed this frame, after the store's rows)
    if (!inst_base && instances.empty()) return VK_NULL_HANDLE;

    // (the instances: written into their buffer in the command buffer's own order, so no frame in flight reads another's)
    const uint32_t count = inst_base + dyn;
    if (count > S.instances_capacity) {
        if (S.instances) {
            const VkBuffer b = S.instances;
            const VmaAllocation m = S.instances_memory;
            later(S, [b, m] { destroy_buffer(b, m); });
        }
        const uint32_t cap = std::max<uint32_t>(1024, count + count / 2);
        if (!create_device_buffer((uint64_t)cap * sizeof(VkAccelerationStructureInstanceKHR),
                                  VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                      VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  S.instances, S.instances_memory))
            return S.instances = VK_NULL_HANDLE, S.instances_capacity = 0, VK_NULL_HANDLE;
        S.instances_address = address_of(S.instances), S.instances_capacity = cap;
        if (persist) T.resync();   // (ours, not #727's: the buffer is new, every row is written)
    }
    VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    tg.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    tg.geometry.instances.data.deviceAddress = S.instances_address;
    VkAccelerationStructureBuildGeometryInfoKHR ti{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    ti.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    ti.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    ti.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    ti.geometryCount = 1, ti.pGeometries = &tg;
    if (S.instances_capacity != S.tlas_capacity || !S.tlas) {
        VkAccelerationStructureBuildSizesInfoKHR sz{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        as_sizes(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &ti, &S.instances_capacity, &sz);
        if (S.tlas) {
            const VkAccelerationStructureKHR as = S.tlas;
            const VkBuffer b = S.tlas_buffer;
            const VmaAllocation m = S.tlas_memory;
            later(S, [as, b, m] {
                as_destroy(dev.device, as, nullptr);
                destroy_buffer(b, m);
            });
            S.tlas = VK_NULL_HANDLE;
        }
        if (sz.buildScratchSize > S.scratch_bytes ||
            !make_as(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, sz.accelerationStructureSize, S.tlas, S.tlas_buffer, S.tlas_memory, nullptr))
            return S.tlas = VK_NULL_HANDLE, S.tlas_capacity = 0, VK_NULL_HANDLE;
        S.tlas_capacity = S.instances_capacity, S.tlas_bytes = sz.accelerationStructureSize, S.tlas_scratch = sz.buildScratchSize;
    }
    const int64_t cost_flush0 = cost_on ? prof_now() : 0;   // (ours, not #727's)
    if (persist)   // (ours, not #727's: the store's rows that changed, then the frame's placed instances after them)
        inst::upload(cmd, S.instances, instances.data(), dyn);
    else
        for (uint32_t at = 0; at < count; at += 1024) {   // (65536 bytes an update at most)
            const uint32_t n = std::min<uint32_t>(1024, count - at);
            vkCmdUpdateBuffer(cmd, S.instances, static_cast<uint64_t>(at) * sizeof instances[0], static_cast<uint64_t>(n) * sizeof instances[0], &instances[at]);
        }
    hit::flush(cmd, count);   // (the cut-outs' bits made, and the instances' table written, as the instances were)
    if (hrec::wanted()) hrec::flush(cmd, count);
    if (cost_on)   // (ours, not #727's: what the frame wrote for each instance: the instance, the bits' table, the exact records, the hit records)
        S.cost.flush += prof_now() - cost_flush0, S.cost.flush_bytes += static_cast<uint64_t>(count) * (64 + 16 + (hit::exact_wanted() ? 80 : 0) + (hrec::wanted() ? 208 : 0));
    full_barrier(cmd, "barrier (rt scene: before the top level)");   // (the bottom levels built, the instances written; the scratch free again)
    ti.dstAccelerationStructure = S.tlas;
    ti.scratchData.deviceAddress = S.scratch_address;
    VkAccelerationStructureBuildRangeInfoKHR tr{};
    tr.primitiveCount = count;
    const VkAccelerationStructureBuildRangeInfoKHR* trp = &tr;
    ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (the build records into cmd itself, not through vk_work.h: what this thread recorded reaches cmd first)
    as_build(cmd, 1, &ti, &trp);
    note_work();
    full_barrier(cmd, "barrier (rt scene: the top level built)");
    S.tlas_ok = true, S.tlas_count = count;
    S.frames++, S.st_frames++, S.st_instances += persist ? T.live() - T.suppressed_now() + dyn : count;
    if (persist) {   // (ours, not #727's: the stored instances, counted once a frame as place() counts the others)
        for (int i = 0; i < 3; i++) S.st_masks[i] += T.class_count(i);
        S.st_offview += T.live();
        inst::frame_end(dyn);
    }
    if (S.frames == 1 || S.frames == 30 || S.frames == 300) {   // (ours, not #727's: what the driver holds outside VMA's blocks at the mode's first top level, 30 and 300 frames on: the mode's compute pipelines (ray queries inline the traversal) are made by its first passes, FSR 4's 180 MB before; the memory line says it for a save's load)
        const VmaSplit v = vma_memory_split();
        logf("vk: rt memory: outside VMA's blocks at scene frame %llu: %lld MB (the driver's %llu MB, VMA's blocks %llu MB)", (unsigned long long)S.frames, static_cast<long long>(static_cast<int64_t>(v.used >> 20) - static_cast<int64_t>(v.blocks >> 20)), (unsigned long long)(v.used >> 20), (unsigned long long)(v.blocks >> 20));
    }
    if (S.frames == 1)
        logf("vk: rt scene: the first top level: %u instances of %zu draws noted (%zu bottom levels built in it, %llu waiting), the scene "
             "%ux%u, the camera at %.2f %.2f %.2f",
             count, S.notes.size(), builds.size(), (unsigned long long)waiting, S.cam.width, S.cam.height, S.cam.eye[0], S.cam.eye[1],
             S.cam.eye[2]);
    return S.tlas;
}

// ---- the debug picture --------------------------------------------------------------------------------------------------
bool scene_xfb_wanted(const Program& p) {
    if (!xfb_wanted) return false;
    xfb_wanted = false;
    State& M = st();
    std::lock_guard mk(M.mu);
    // (asked for by this program's note: a draw left out between its note and its record leaves the asking behind)
    if (xfb_pending.on && (xfb_pending.cloth ? xfb_pending.prog == p.key : xfb_pending.pk == mix(p.key, xfb_pending.leaf ? 0x1eaf1eafull : 0xfeedbacc0ull))) return true;   // (a swaying draw: by its program, its pk holds its place)
    xfb_pending = {};
    return false;
}

void scene_program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv) {
    fadeout::program_translated(p, spirv);   // (ours, not #727's: a cut-out program's fade terms, read once: vk_rt_fadeout.h)
    if (emit::on()) emit::program(p, spirv);   // (RX_VK_RT_EMIT_CENSUS: a program made in this run, read as it is made)
    if ((cloth::on() || cloth::fix_on()) && !p.mesh && !p.fallback && !p.compute && spirv.size() == p.stages.size())   // (ours, not #727's: RX_VK_RT_CLOTH_PROBE reads each vertex stage's SPIR-V)
        for (size_t k = 0; k < p.stages.size(); k++)
            if (p.stages[k].nvn_stage == 0) cloth::program_translated(p.key, p.variant, spirv[k]);
    if (!xfb_ok || p.mesh || p.fallback || p.compute || spirv.size() != p.stages.size()) return;
    for (size_t k = 0; k < p.stages.size(); k++) {
        const Stage& stage = p.stages[k];
        // (the family xfb_note takes: a vertex stage with the particles' camera block)
        const bool particles = (stage.info.constant_buffer_mask & (1u << 13)) && stage.info.constant_buffer_used_sizes[13] >= 192;
        if (stage.nvn_stage != 0 || !(particles || (cloth::fix_on() && cloth::flagged(p.key, p.variant) == 1))) continue;   // (the swaying cloth's vertex stages too: ours, not #727's)
        constexpr size_t kXfbFresh = 512;
        State& S = st();
        std::lock_guard lk(S.xfb_mu);
        const uint64_t id = mix(p.key, p.variant);
        if (S.xfb_fresh.emplace(id, spirv[k]).second) S.xfb_fresh_order.push_back(id);
        while (S.xfb_fresh_order.size() > kXfbFresh) S.xfb_fresh.erase(S.xfb_fresh_order.front()), S.xfb_fresh_order.pop_front();
        return;
    }
}

VkShaderModule scene_xfb_module(const Program& p) {
    State& S = st();
    const uint64_t id = mix(p.key, p.variant), frame = texture_frame_no();
    std::lock_guard lk(S.xfb_mu);
    State::XfbModule& m = S.xfb_modules[id];
    if (m.done) return m.module;
    if (const auto fresh = S.xfb_fresh.find(id); fresh != S.xfb_fresh.end()) {   // (translated in this run: made here, at once)
        std::vector<uint32_t> spv = std::move(fresh->second);
        S.xfb_fresh.erase(fresh);
        if (xfb_mode() == 2) {   // (the test: written, never made nor drawn with)
            const std::vector<uint32_t> before = spv;
            if (xfb_patch(spv)) xfb_dump(id, "translated in this run", before, spv);
            m.retry = frame + 100000;
            return VK_NULL_HANDLE;
        }
        if (xfb_patch(spv)) {
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = spv.size() * 4, mi.pCode = spv.data();
            if (vkCreateShaderModule(dev.device, &mi, nullptr, &m.module) == VK_SUCCESS) {
                m.done = true;
                static std::atomic<int> told{0};
                if (told++ < 24)
                    logf("vk: rt scene: a capturing vertex stage made from the SPIR-V in memory (program id %016llx, translated in this run)",
                         (unsigned long long)id);
                return m.module;
            }
            m.module = VK_NULL_HANDLE;
        }
    }
    if (m.retry && frame >= m.retry) m.retry = 0;
    if (!m.retry && !S.xfb_scanning) S.xfb_scanning = true, xfb_scan(S);
    return VK_NULL_HANDLE;
}

size_t scene_xfb_prepare(const std::vector<std::pair<uint64_t, uint64_t>>& programs) {   // (ours, not #727's: the cloth capture's stages made before the first draw, vk_rt_cloth.cpp)
    State& S = st();
    if (!xfb_ok) return 0;
    {
        std::lock_guard lk(S.xfb_mu);
        for (const auto& [key, variant] : programs) S.xfb_modules[mix(key, variant)];
        if (S.xfb_scanning) return 0;   // (a scan is under way: its answer is for the next count)
        S.xfb_scanning = true;
    }
    xfb_scan_run(S);
    size_t ready = 0;
    std::lock_guard lk(S.xfb_mu);
    for (const auto& [key, variant] : programs) ready += S.xfb_modules[mix(key, variant)].done ? 1 : 0;
    return ready;
}

VkShaderModule scene_xfb_prepared(const Program& p) {   // (ours, not #727's: the stage the preparation made, none asked of the cache)
    State& S = st();
    std::lock_guard lk(S.xfb_mu);
    const auto it = S.xfb_modules.find(mix(p.key, p.variant));
    return it != S.xfb_modules.end() && it->second.done ? it->second.module : VK_NULL_HANDLE;
}

void scene_xfb_drop() {
    State& M = st();
    std::lock_guard mk(M.mu);
    // (its draw's number taken all the same; a caster of a cascade the top level lacks this time: counted with those left out)
    if (xfb_pending.on) M.mesh_nth[xfb_pending.pk]++, M.st_xfb_dropped++, M.st_cascade_left[R_CAPTURE] += xfb_pending.leaf ? 0 : 1;
    xfb_pending = {};
}

bool scene_xfb_begin(VkCommandBuffer cmd) {
    State& M = st();
    std::lock_guard mk(M.mu);
    State::XfbPending& x = xfb_pending;
    const uint64_t bytes = (32 + (uint64_t)x.corners * 16 + 63) & ~63ull;
    if (!x.on || !M.xfb || M.xfb_used + bytes > M.xfb_bytes) return false;
    x.at = M.xfb_used, x.begun = true;
    M.xfb_used += bytes;
    const VkDeviceSize offset = x.at + 32, size = (VkDeviceSize)x.corners * 16;
    // (the transform feedback calls record into cmd itself, not through vk_work.h, as the builds do: with RX_VK_RECORDER=thread
    // the pass's begin, the capture pipeline's bind and the draw before are still packets in the ring until this boundary, and
    // without it these calls reached cmd first, outside the pass, from this thread while the recorder thread used its pool:
    // the Market's device lost of 11-16, VUID-vkCmdBeginTransformFeedbackEXT-None-04128 and -renderpass)
    ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);
    xfb_bind(cmd, 0, 1, &M.xfb, &offset, &size);
    ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (nothing queued since: a no-op; tests/test_recorder_sync.py wants it at each call)
    xfb_begin(cmd, 0, 0, nullptr, nullptr);
    return true;
}

/// (ours, not #727's) A swaying draw's entry given up: its bottom level, its micromap, its slot back to the pool, its key out of the list
void erase_cloth_entry(State& S, uint64_t key) {
    const auto it = S.meshes.find(key);
    if (it != S.meshes.end()) {
        drop_blas(S, it->second.b);
        drop_micromap(S, it->second);
        S.mesh_pool.give(it->second.slot);
        S.meshes.erase(it);
    }
    S.cloth_mesh_keys.erase(key);
}

void scene_xfb_end(VkCommandBuffer cmd) {
    ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT);   // (the captured draw, a packet, reaches cmd before the capture ends)
    xfb_end(cmd, 0, 0, nullptr, nullptr);
    State& M = st();
    std::lock_guard mk(M.mu);
    const State::XfbPending x = xfb_pending;
    xfb_pending = {};
    if (!x.on || !x.begun) return;
    const uint64_t frame_now = texture_frame_no();
    MeshEntry& e = M.meshes[mix(x.pk, M.mesh_nth[x.pk]++)];
    if (x.cloth) {   // (ours, not #727's: the entry is captured now; a different shape under the key it had is counted: the order of the draws moved the pieces)
        if (e.has_note && e.cloth_shape && e.cloth_shape != x.shape) M.st_cloth_swapped++, M.tot_cloth_swapped++;
        e.cloth_used = frame_now, e.cloth_shape = x.shape;
    }
    e.cascade = x.cloth ? x.cloth_cascade : !x.leaf, e.ccw = x.ccw, e.program = x.pk, e.xfb = true, e.leaf = x.leaf, e.leaf_cut = x.leaf_cut;
    if (x.cloth) e.has_note = true, e.cloth_cascade = x.cloth_cascade, e.note = x.note, M.cloth_mesh_keys.insert(mix(x.pk, M.mesh_nth[x.pk] - 1));   // (ours, not #727's: the swaying cloth: placed by place() with its rest shape's note; its key kept for the keeping and the places' lists)
    if (!e.slot) {
        e.slot = take_mesh_slot(M);
        if (!e.slot && x.cloth) {   // (ours, not #727's: no slot left: the swaying draw captured longest ago gives its up (not one of this frame's, nor of the last few: their counts are being read)
            std::vector<cloth_keep::Rec> recs;
            for (const uint64_t k : M.cloth_mesh_keys)
                if (const auto f = M.meshes.find(k); f != M.meshes.end() && f->second.slot && f->second.cloth_used + 8 < frame_now)
                    recs.push_back({k, f->second.slot, f->second.cloth_used, f->second.cloth_shape, f->second.b.as != VK_NULL_HANDLE});
            uint64_t victim = 0;
            if (cloth_keep::victim(recs, frame_now, cloth_keep_frames(), &victim)) {
                erase_cloth_entry(M, victim);
                M.st_cloth_evicted++, M.tot_cloth_evicted++;
                e.slot = take_mesh_slot(M);
            }
        }
        if (!e.slot) { M.st_noslot++, M.tot_noslot++; return; }
    }
    // (the corners it is sized for: the draw's own count, by steps, so a few particles more or less keep the bottom level's room)
    const uint32_t want = (x.corners + 3 * 256 - 1) / (3 * 256) * (3 * 256);
    if (want > e.cap || want * 2 < e.cap || e.cards) {
        drop_blas(M, e.b);
        drop_micromap(M, e);
        e.cap = want, e.cards = false;
    }
    const uint64_t bytes = ((uint64_t)e.cap * 12 + 15) & ~15ull;
    MeshPush mp{};
    // (a falling leaf's triangles: into the leaves' arena, for the next frame's top level)
    if (x.leaf ? M.leaf_arena_used + bytes > M.leaf_arena_bytes : M.mesh_arena_used + bytes > M.mesh_arena_bytes) return;
    if (!invert4(x.vp, mp.inv_vp)) return;
    if (M.log_frame) {   // (the draw's first triangle as last read back: its clip positions, and where they are in the world)
        invalidate_mapped(M.mesh_counts_memory, kMeshSlots * kMeshSlotWords * 4);
        const uint32_t* slot = M.mesh_counts_map + (size_t)e.slot * kMeshSlotWords;
        char line[700];
        int n = snprintf(line, sizeof line, "vk: rt scene log: captured %016llx: %u corners now, %u read back;", (unsigned long long)x.pk, x.corners, slot[0]);
        for (uint32_t c = 0; c < 3; c++) {
            float q[4];
            std::memcpy(q, &slot[1 + c * 40], 16);
            q[2] = 2.0f * q[2] - q[3];
            float w[4];
            for (int r = 0; r < 4; r++) w[r] = mp.inv_vp[r * 4] * q[0] + mp.inv_vp[r * 4 + 1] * q[1] + mp.inv_vp[r * 4 + 2] * q[2] + mp.inv_vp[r * 4 + 3] * q[3];
            n += snprintf(line + n, sizeof line - n, " clip %.3f %.3f %.3f %.3f -> world %.2f %.2f %.2f |", q[0], q[1], q[2], q[3], w[0] / w[3], w[1] / w[3], w[2] / w[3]);
        }
        logf("%s", line);
    }
    mp.records = M.xfb_address + x.at, mp.result = x.leaf ? M.leaf_arena_address + M.leaf_arena_used : M.mesh_arena_address + M.mesh_arena_used;
    mp.count = M.mesh_counts_address + (uint64_t)e.slot * kMeshSlotWords * 4;
    mp.words = 4, mp.cap = e.cap, mp.pos = 0, mp.header = 8 | 0x80000000u;   // (no validity word; the depth as Vulkan's)
    end_pass(cmd);
    vkCmdFillBuffer(cmd, M.xfb, x.at, 4, x.corners);   // (the header's count)
    full_barrier(cmd, "barrier (rt scene: before a captured draw's positions are read)");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, M.mesh);
    vkCmdPushConstants(cmd, M.mesh_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof mp, &mp);
    vkCmdDispatch(cmd, (e.cap + 63) / 64, 1, 1);
    full_barrier(cmd, "barrier (rt scene: a captured draw's triangles written)");
    descriptors_disturbed();
    if (x.leaf) {
        MeshDraw md{mix(x.pk, M.mesh_nth[x.pk] - 1), 0, e.cap, false, 0};
        md.vertices = M.leaf_arena_address + M.leaf_arena_used;
        M.leaf_late.push_back(md);
        M.leaf_arena_used += bytes;
        M.st_xfb++;
        return;
    }
    MeshDraw md{mix(x.pk, M.mesh_nth[x.pk] - 1), M.mesh_arena_used, e.cap, false, 0};
    M.mesh_draws.push_back(md);
    M.mesh_arena_used += bytes;
    M.st_mesh++, M.st_mesh_cascade += e.cascade, M.st_xfb++, M.st_mesh_tris += x.corners / 3, M.st_mesh_cap += e.cap / 3;
}

bool scene_mesh_capture_wanted() {
    const bool w = native_wanted;
    native_wanted = false;
    return w;
}

void scene_mesh_drop() {
    if (!scene_supported()) return;
    State& M = st();
    std::lock_guard mk(M.mu);
    M.mesh_pending = false;
    if (M.native_pending) M.mesh_nth[M.native_pk]++, M.native_pending = false, M.st_native_dropped++;   // (its draw's number taken all the same)
}

void scene_after_draw(VkCommandBuffer cmd, const NvnState&, const Program& p, const DrawArgs& d, const DrawTargets& at) {
    if (d.mesh && p.fallback && scene_supported()) {
        State& M = st();
        std::lock_guard mk(M.mu);
        if (M.mesh_pending && M.frame == texture_frame_no()) capture_mesh(M, cmd, p);
        M.mesh_pending = false;
    }
    const int dm = debug_mode();
    // (RX_VK_RT_SCENE_EARLY=1, a test: the top level built where the mask part asks for it, at the light mask's combine, so
    // the debug picture shows what that part traces against: what is drawn after it is there a frame late)
    static const bool early = env_int("RX_VK_RT_SCENE_EARLY", 0) != 0;
    if (early && dm && p.key == 0xd8180bd8c6ecc77bull && scene_supported()) {
        end_pass(cmd);
        scene_tlas(cmd);
        return;
    }
    if (!dm || p.key != 0x1a7482c0ec9991eaull || !scene_supported()) return;   // (the world's lighting composite: the opaque scene is whole)
    State& S = st();
    std::lock_guard lk(S.mu);
    Texture* color = at.n > 0 ? at.color[0] : nullptr;
    if (!color || S.frame != texture_frame_no() || !S.cam.valid || !S.depth || at.width != S.cam.width || at.height != S.cam.height ||
        color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT) || !make_debug(S))
        return;
    const VkAccelerationStructureKHR tlas = scene_tlas(cmd);
    if (!tlas || dm == 100 || !S.materials) return;   // ("build": the structure alone, for its cost)
    // (the camera read here from the scene's own draws, as each draw reads its block (ub_read: the stream's uniform updates
    // over guest memory). RX_VK_RT_DEBUG_VIEW=shared, or "view" as the debug file's fourth word: the mask part's rt::view()
    // instead, to check it against the depth: taken with memory_read_as_submitted it was not this frame's camera, and 13% of
    // the rays stopped short of the ground (results/scene/m8-tlas-shared.png beside m8-tlas-own.png))
    static const bool shared_env = getenv("RX_VK_RT_DEBUG_VIEW") && !strcmp(getenv("RX_VK_RT_DEBUG_VIEW"), "shared");
    const View& v = view();
    const bool shared = (shared_env || S.debug_shared_view.load(std::memory_order_relaxed)) && v.valid && v.frame == texture_frame_no() &&
                        v.depth && v.width == at.width && v.height == at.height;
    const VkImageView dv = shared ? view_of(S, v.depth, 0, 0) : view_of(S, S.depth, S.depth_level, S.depth_layer);
    const VkImageView cv = view_of(S, color, at.color_level[0], at.color_layer[0]);
    struct {
        float inv_vp[16], eye[4];
        int32_t size[2], mode;
        float t_max, gain, tol;
        uint32_t mask, point;
        float sun[4];
    } pc{};
    static_assert(sizeof pc == 128, "rt_scene_debug.comp's push constants");
    if (v.sun_known) std::memcpy(pc.sun, v.sun, 12), pc.sun[3] = 1.0f;
    // (RX_VK_RT_DEBUG_POINT=<x>,<y>, of the picture, 0 to 1: the point whose hit or cover the log names; 0.5,0.85 unset)
    static const uint32_t point = [] {
        float x = 0.5f, y = 0.85f;
        if (const char* e = getenv("RX_VK_RT_DEBUG_POINT")) sscanf(e, "%f,%f", &x, &y);
        return (uint32_t)(std::clamp(x, 0.0f, 1.0f) * 65535.0f) | (uint32_t)(std::clamp(y, 0.0f, 1.0f) * 65535.0f) << 16;
    }();
    pc.point = point;
    if (!dv || !cv) return;
    if (shared) std::memcpy(pc.inv_vp, v.inv_view_proj, sizeof pc.inv_vp), std::memcpy(pc.eye, v.eye, 12);
    else if (invert4(S.cam.vp, pc.inv_vp)) std::memcpy(pc.eye, S.cam.eye, 12);
    else return;
    static const float gain = getenv("RX_VK_RT_DEBUG_GAIN") ? (float)atof(getenv("RX_VK_RT_DEBUG_GAIN")) : 1.0f;
    pc.size[0] = (int32_t)at.width, pc.size[1] = (int32_t)at.height, pc.mode = dm - 1;
    pc.t_max = 100000.0f, pc.gain = gain, pc.tol = 0.005f;
    static const uint32_t cull = getenv("RX_VK_RT_DEBUG_MASK") ? (uint32_t)strtoul(getenv("RX_VK_RT_DEBUG_MASK"), nullptr, 0) & 0xff : 0xff;
    pc.mask = S.debug_now.load(std::memory_order_relaxed) >= 0 ? S.debug_mask.load(std::memory_order_relaxed) : cull;
    end_pass(cmd);
    if (hrec::is_mode(dm) && !getenv("RX_VK_RT_DEBUG_MASK") && S.debug_now.load(std::memory_order_relaxed) < 0) pc.mask = kOpaque | kCutout | kSkinned | kFoliage | kLate;   // (ours, not #727's: the textured hit views take what the camera sees, not the shadow casters and blockers: they have no lit draw, so no colour)
    if (hrec::is_mode(dm)) return hrec::debug(cmd, tlas, S.point, dv, cv, &pc, at.width, at.height);   // (RX_VK_RT_HIT: vk_rt_hitrec.h)
    GprofSpan gp(cmd, "rt scene: the debug picture");
    VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    wa.accelerationStructureCount = 1, wa.pAccelerationStructures = &tlas;
    const VkDescriptorImageInfo di{S.point, dv, VK_IMAGE_LAYOUT_GENERAL}, ci{VK_NULL_HANDLE, cv, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorBufferInfo bi{S.counters, 0, 64}, mi{S.materials, 0, (uint64_t)kMaterials * 32};
    const VkDescriptorBufferInfo ai[2] = {{hit::table(), 0, VK_WHOLE_SIZE}, {hit::bits(), 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[7]{};
    for (uint32_t i = 0; i < 7; i++) w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[4].pBufferInfo = &mi;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[0].pNext = &wa;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &di;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[2].pImageInfo = &ci;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[3].pBufferInfo = &bi;
    w[5].descriptorType = w[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, w[5].pBufferInfo = &ai[0], w[6].pBufferInfo = &ai[1];
    full_barrier(cmd, "barrier (rt scene: before the debug picture)");   // (the scene's colour and depth, drawn before)
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.debug);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, S.debug_layout, 0, scene_alpha() ? 7 : 5, w);
    descriptors_disturbed();   // (the next dispatch pushes all of its own again: vk_draw.cpp mask_stabilize)
    vkCmdPushConstants(cmd, S.debug_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cmd, (at.width + 7) / 8, (at.height + 7) / 8, 1);
    full_barrier(cmd, "barrier (rt scene: the debug picture drawn)");
    if (S.debug_frames++ == 0)
        logf("vk: rt scene: the debug picture over #%u %ux%u (depth #%u), %u instances, the view %s", color->id, at.width, at.height,
             (shared ? v.depth : S.depth)->id, S.tlas_count, shared ? "rt::view()'s" : "read from the scene's draws");
}

// ---- the frame's end ----------------------------------------------------------------------------------------------------
void scene_present() {
    if (!scene_supported()) return;
    State& S = st();
    std::lock_guard lk(S.mu);
    S.presents++;
    if (S.presents % 30 == 0) debug_file_read(S);
    if (S.log_frame && S.frame == texture_frame_no()) {   // (the logged frame is over: its programs' SPIR-V, once)
        S.log_frame = false, S.log_done = true, S.log_force = false;
        logf("vk: rt scene log: frame %llu, %zu draws taken", (unsigned long long)S.frame, S.notes.size());
        dump_spirv(std::move(S.spv_keys));
        S.spv_keys.clear();
    }
    free_dead(S);
    // (what no frame asked for in a while goes; over the budget, the least recently used first)
    if (S.presents % 64 == 0 && (!S.blas.empty() || !S.skins.empty() || !S.meshes.empty())) {
        static const uint64_t keep = (uint64_t)std::max(env_int("RX_VK_RT_KEEP", 900), 64);
        static const uint64_t budget = [] {
            const uint64_t vram_mb = device_vram_bytes() >> 20;
            const uint64_t mb = static_cast<uint64_t>(std::clamp(env_int("RX_VK_RT_BLAS_MB", static_cast<int>(rt::default_blas_mb(vram_mb))), 16, 16384));
            logf("vk: rt scene: bottom levels kept under %llu MB (the card's %llu MB of video memory; RX_VK_RT_BLAS_MB sets it)",
                 static_cast<unsigned long long>(mb), static_cast<unsigned long long>(vram_mb));
            return mb << 20;
        }();
        const uint64_t now = texture_frame_no();
        for (auto it = S.blas.begin(); it != S.blas.end();) {
            if (now - it->second.used > keep && !inst::store().pinned(&it->second)) {   // (the last: ours, not #727's: a slot of the instance store uses it)
                drop_blas(S, it->second);
                it = S.blas.erase(it);
                S.st_evicted++;
            } else {
                ++it;
            }
        }
        for (auto it = S.skins.begin(); it != S.skins.end();) {   // (a character gone from the view: its own goes sooner)
            if (now - it->second.used > 120) {
                drop_blas(S, it->second);
                it = S.skins.erase(it);
            } else {
                ++it;
            }
        }
        {
            std::vector<uint64_t> expired;   // (ours, not #727's: a swaying draw's entry not captured for the keeping's time is given up whole, its slot back)
            for (auto it = S.meshes.begin(); it != S.meshes.end(); ++it) {
                if (it->second.has_note && cloth_keep_frames()) {
                    if (now - it->second.cloth_used > cloth_keep_frames()) expired.push_back(it->first);
                } else if (now - it->second.b.used > 120 && it->second.b.as) {
                    drop_blas(S, it->second.b), drop_micromap(S, it->second);
                }
            }
            for (const uint64_t k : expired) erase_cloth_entry(S, k), S.st_cloth_expired++, S.tot_cloth_expired++;
        }
        S.blas_budget = budget;
        warp_free_pass(S, now);   // (ours, not #727's: 3 frames after a camera jump)
        vram_idle_pass(S, now);   // (ours, not #727's: over the video memory's bound the idle bottom levels go at once, with the store or without it)
        inst_bound_pass(S, now, budget);   // (ours, not #727's: the store's kept models let go, the least recently drawn first, where the bounds say)
        if (S.blas_bytes > budget) {
            // (ours, not #727's: budgetkeep=0|1, RX_VK_RT_BUDGET_KEEP (default on): over the budget the bottom levels nothing refers to go first, the oldest first; the ones a remembered copy, a static shadow caster or a draw of the frame refers to stay until the count is a quarter over the budget. With the instance store off
            // nothing is pinned: the whole kept set was evictable and rebuilt moments later (the pond in full3, with a control file's probes: 13,634 built and 3,026 let go in one interval), the models the mirror sees and the camera does not flickering in and out)
            static const bool keep_env = env_int("RX_VK_RT_BUDGET_KEEP", 1) != 0;
            const bool keep_referred = casters::budgetkeep_word() >= 0 ? casters::budgetkeep_word() != 0 : keep_env;
            const uint64_t hard = budget + budget / 4;
            if (keep_referred) {
                std::vector<std::pair<uint64_t, Geo>> orphans;
                uint64_t spared = 0, spared_bytes = 0;
                blas_orphans(S, now, 2, orphans, spared, spared_bytes);
                for (const auto& [u, geo] : orphans) {
                    if (S.blas_bytes <= budget) break;
                    const auto it = S.blas.find(geo);
                    if (it == S.blas.end()) continue;
                    note_freed(S, geo, now);
                    drop_blas(S, it->second);
                    S.blas.erase(it);
                    S.st_evicted++, S.st_budget_orphans++;
                }
            }
            if (S.blas_bytes > (keep_referred ? hard : budget)) {
                std::vector<std::pair<uint64_t, const Geo*>> by_age;
                for (auto& kv : S.blas)
                    if (kv.second.as && now - kv.second.used > 2 && !inst::store().pinned(&kv.second)) by_age.push_back({kv.second.used, &kv.first});
                std::sort(by_age.begin(), by_age.end());
                for (const auto& [used, geo] : by_age) {
                    if (S.blas_bytes <= (keep_referred ? hard : budget)) break;
                    const Geo g = *geo;
                    note_freed(S, g, now);
                    drop_blas(S, S.blas[g]);
                    S.blas.erase(g);
                    S.st_evicted++, S.st_budget_referred++, S.tot_budget_referred++;
                }
            }
        }
    }
    if (debug_mode() && S.presents % 120 == 0) debug_counters_log(S);
    if (S.presents % 600 == 0 && S.st_frames) {
        const double f = (double)S.st_frames;
        char left[400] = "";
        int n = 0;
        for (int i = 1; i < R_COUNT && n < 360; i++)
            if (S.st_reasons[i]) n += snprintf(left + n, sizeof left - n, "%s%s %.1f", n ? ", " : "", reason_names[i], S.st_reasons[i] / f);
        logf("vk: rt scene: %zu bottom levels and %zu skinned or terrain ones (%llu MB in all; %llu built, %llu built again, %llu let go "
             "since the last line), the top level %u KB; a frame: %.1f instances (%.1f opaque, %.1f cutout, %.1f skinned; %.1f only in the "
             "sun's cascades; %.1f carried from the frame before) of %.1f draws "
             "taken, %.0f triangles built, %.1f skinned draws "
             "(%.0f triangles) skinned and built, %.1f terrain patches (%.0f triangles) placed and built, %.1f builds waiting, %.3f "
             "ms CPU in the top level and %.3f in the draws' notes; %u materials (a frame: %.1f lit draws asked, %.1f known, %.1f "
             "without textures, %.1f held off, %.1f looked up; %llu means asked, %llu taken); mesh draws: %.1f captured a frame (%.1f of them a cascade's; %.1f kept from a frame before; %.1f drawn natively run through their fallback, %.1f not run; %.1f captured by transform feedback, %.1f not), %.0f "
             "triangles in room for %.0f, %.1f in the top level, %.1f cut by a micromap; cutouts: %.1f cut by a micromap a frame, %llu "
             "micromaps built, %llu terrain patches' holes; left out: %s",
             S.blas.size(), S.skins.size(), (unsigned long long)(S.blas_bytes >> 20), (unsigned long long)S.st_built,
             (unsigned long long)S.st_rebuilt, (unsigned long long)S.st_evicted, (unsigned)(S.tlas_bytes >> 10), S.st_instances / f,
             S.st_masks[0] / f, S.st_masks[1] / f, S.st_masks[2] / f, S.st_offview / f, S.st_carried / f, S.st_reasons[R_TAKEN] / f, S.st_tris / f, S.st_skins / f, S.st_skin_tris / f, S.st_terrain / f, S.st_terrain_tris / f,
             S.st_waiting / f, S.st_ns / 1e6 / f, S.st_note_frames ? S.st_note_ns / 1e6 / (double)S.st_note_frames : 0.0, S.materials_next - 1,
             S.st_mat[0] / f, S.st_mat[1] / f, S.st_mat[2] / f, S.st_mat[3] / f, S.st_mat[4] / f, (unsigned long long)S.st_mat[5],
             (unsigned long long)S.st_mat[6], S.st_mesh / f, S.st_mesh_cascade / f, S.st_mesh_kept / f, S.st_native_asked / f, S.st_native_dropped / f, S.st_xfb / f, S.st_xfb_dropped / f, S.st_mesh_tris / f, S.st_mesh_cap / f, S.st_foliage / f, S.st_cards / f,
             S.st_cut / f, (unsigned long long)S.st_cut_built, (unsigned long long)S.st_holes, *left ? left : "nothing");
        if (S.st_leaves) logf("vk: rt scene: falling leaves: %.1f draws a frame captured for the sun's rays", S.st_leaves / f);
        S.st_leaves = 0;
        S.st_frames = S.st_notes = S.st_instances = S.st_built = S.st_rebuilt = S.st_evicted = S.st_waiting = S.st_tris = 0;
        S.st_skins = S.st_skin_tris = S.st_terrain = S.st_terrain_tris = 0;
        std::memset(S.st_masks, 0, sizeof S.st_masks);
        S.st_offview = S.st_carried = 0;
        std::memset(S.st_mat, 0, sizeof S.st_mat);
        S.st_mesh = S.st_mesh_tris = S.st_mesh_cap = S.st_foliage = S.st_cards = S.st_cut = S.st_cut_built = S.st_mesh_kept = S.st_mesh_cascade = S.st_holes = 0;
        S.st_native_asked = S.st_native_dropped = S.st_xfb = S.st_xfb_dropped = 0;
        S.st_ns = S.st_note_ns = 0, S.st_note_frames = 0;
        {
            char casc[400] = "";
            int cn = 0;
            for (int i = 1; i < R_COUNT; i++)
                if (S.st_cascade_left[i]) cn += snprintf(casc + cn, sizeof casc - cn, "%s%s %.1f", cn ? ", " : "", reason_names[i], S.st_cascade_left[i] / f);
            logf("vk: rt scene: a frame, draws of the sun's cascades left out: %s; %.1f instances kept from when the camera drew them, "
                 "%.1f skinned objects out of view; %zu casters of the static shadow map kept",
                 *casc ? casc : "none", S.st_remembered / f, S.st_skin_kept / f, S.statics.size());
            if (S.static_draws) {
                char left[400] = "";
                int ln = 0;
                size_t terrain = 0;
                for (const Note& x : S.statics) terrain += x.terrain;
                for (int i = 0; i < R_COUNT; i++)
                    if (S.static_left[i]) ln += snprintf(left + ln, sizeof left - ln, "%s%s %llu", ln ? ", " : "", reason_names[i], (unsigned long long)S.static_left[i]);
                size_t mesh_built = 0, mesh_tris = 0;
                for (const uint64_t key : S.static_mesh_keys)
                    if (const auto it = S.meshes.find(key); it != S.meshes.end() && it->second.b.built) mesh_built++, mesh_tris += it->second.cap / 3;
                if (S.static_merge)   // (a part drawn again: no mesh draw of it captured; the pool's are the area's first batch's)
                    logf("vk: rt scene: the static shadow map's last batch, drawn again in part: %llu draws (%llu mesh draws, not captured "
                         "again), %llu casters added; the area's: %zu mesh draws built (%zu triangles), %zu casters kept (%zu terrain "
                         "patches); by reason: %s",
                         (unsigned long long)S.static_draws, (unsigned long long)S.static_mesh, (unsigned long long)S.static_added,
                         mesh_built, mesh_tris, S.statics.size(), terrain, left);
                else
                logf("vk: rt scene: the static shadow map's last batch: %llu draws, %llu of them mesh draws (%llu asked to run their "
                     "fallback, %llu captured, %zu built: %zu triangles), %zu casters kept (%zu terrain patches); by reason: %s",
                     (unsigned long long)S.static_draws, (unsigned long long)S.static_mesh, (unsigned long long)S.static_mesh_asked,
                     (unsigned long long)S.static_mesh_done, mesh_built, mesh_tris, S.statics.size(), terrain, left);
            }
            S.st_remembered = 0, S.st_skin_kept = 0;
        }
        std::memset(S.st_cascade_left, 0, sizeof S.st_cascade_left);
        std::memset(S.st_reasons, 0, sizeof S.st_reasons);
    }
    if (S.presents % 600 == 0) inst::report(), glass::report(), window_report(S);
    if (S.presents % 600 == 0 && inst::active())
        casters::report_kept(S.presents, inst::stable(), [](uint32_t row) { return inst::store().kind(row) != inst::kFree; }, S.preloaded, inst_limits().max_preload);   // (ours, not #727's: real and drawn now, real and kept, shadow-only)
    cloth::end_frame(S.presents);   // (ours, not #727's: RX_VK_RT_CLOTH_PROBE, every 600 presents)
    if (S.presents % 600 == 0) memory_report(S);   // (ours, not #727's: what our parts hold of the video memory, counted at our allocation sites)
    if (S.presents % 600 == 0 && (S.st_swap || S.st_swap_pairs || S.st_swap_coarser)) {   // (ours, not #727's: the remembered copies a level of detail replaced, by program, the top few)
        std::vector<std::pair<uint32_t, uint64_t>> top;
        for (const auto& kv : S.swap_by_program) top.push_back({kv.second, kv.first});
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string list;
        for (size_t i = 0; i < top.size() && i < 4; i++) {
            char one[48];
            std::snprintf(one, sizeof one, "%s%016llx x%u", list.empty() ? "" : ", ", (unsigned long long)top[i].second, top[i].first);
            list += one;
        }
        std::string coarser;
        {
            std::vector<std::pair<uint32_t, uint64_t>> ctop;
            for (const auto& kv : S.swap_coarser_by_program) ctop.push_back({kv.second, kv.first});
            std::sort(ctop.begin(), ctop.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            for (size_t i = 0; i < ctop.size() && i < 4; i++) {
                char one[48];
                std::snprintf(one, sizeof one, "%s%016llx x%u", coarser.empty() ? "" : ", ", (unsigned long long)ctop[i].second, ctop[i].first);
                coarser += one;
            }
        }
        logf("vk: rt scene: %llu remembered copies let go as replaced by a level of detail since the last line (something stands where they stood, began to be drawn as they stopped, and was never drawn with them); %llu pairs of "
             "geometries drawn together learnt (parts of one thing; %zu known); keptswap=0 keeps them all, keptswap=2 takes a coarser replacer too (%llu copies were kept since the last line for a replacer under %d %% of their triangles, by program: %s); by program: %s", (unsigned long long)S.st_swap, (unsigned long long)S.st_swap_pairs, S.codrawn.size(), (unsigned long long)S.st_swap_coarser, std::clamp(env_int("RX_VK_RT_KEPT_SWAP_MIN_PCT", 50), 0, 100), coarser.c_str(), list.c_str());
        S.st_swap = S.st_swap_pairs = S.st_swap_coarser = 0, S.swap_by_program.clear(), S.swap_coarser_by_program.clear();
    }
    if (S.presents % 600 == 0 && (S.st_gone || S.st_gone_spared)) {   // (ours, not #727's: the remembered copies the game has replaced, let go: by program, the top few)
        std::vector<std::pair<uint32_t, uint64_t>> top;
        for (const auto& kv : S.gone_by_program) top.push_back({kv.second, kv.first});
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string list;
        for (size_t i = 0; i < top.size() && i < 4; i++) {
            char one[48];
            std::snprintf(one, sizeof one, "%s%016llx x%u", list.empty() ? "" : ", ", (unsigned long long)top[i].second, top[i].first);
            list += one;
        }
        logf("vk: rt scene: %llu remembered copies let go as replaced by the game since the last line (%llu proven by the sun cascades, which draw their geometry and have not drawn the copy for %d frames or more, in view or not; the rest wholly in the "
             "camera's view, nearer than they were last drawn, for a geometry no cascade draws); %llu spared because the static shadow map holds a caster at their place; keptgone=0 keeps them all; by program: %s",
             (unsigned long long)S.st_gone, (unsigned long long)S.st_gone_proof, 20, (unsigned long long)S.st_gone_spared, list.c_str());
        S.st_gone = S.st_gone_proof = S.st_gone_spared = 0, S.gone_by_program.clear();
    }
    cloth::fix_report(S.presents);  // (ours, not #727's: the swaying cloth's capture, every 600 presents)
    casters::end(S.presents);   // (ours, not #727's: the census's frame ends; its line every 600 presents)   // (ours, not #727's)
    if (S.presents % 600 == 0) inst_bound_report(S, texture_frame_no());   // (ours, not #727's: also with the store off, for the bottom levels and the video memory)
    if (cost::enabled() && S.presents % 600 == 0) cost::report(S.cost);   // (ours, not #727's: the means of the timed frames, one line sorted)
    cost::frame_next(S.presents);   // (ours, not #727's: whether the next frame is timed)
    big::present(S.presents);   // (ours, not #727's: the leave list's control file every 30 presents, the biggest instances told every 600)
    who::present();   // (ours, not #727's: the sun probes' answers, vk_rt_scene_who.h)
}

} // namespace mkwvk::rt
