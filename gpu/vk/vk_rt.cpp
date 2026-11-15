// (longshot) Ray-traced ambient occlusion: see vk_rt.h. RX_VK_RTAO=1 turns it on; the other switches are rt_policy.h's
// Settings (RX_VK_RTAO_RADIUS, _STRENGTH, _BIAS, _TRIANGLES, _DEBUG) and Shape (RX_VK_RTAO_QUALITY, _RAYS, _SCALE,
// _DENOISE, _HISTORY, _BUILD_EVERY).
//
// A frame: each fallback mesh draw of the scene's depth prepass has its records unprojected into the frame slot's
// vertex buffer (note_geometry: shaders/rt_extract.comp, one dispatch a draw, its triangle count added on the GPU). Each
// vertex draw of that prepass has the clip positions its vertex stage writes captured by transform feedback
// (note_vertex_draw, capture_begin: the stage's module is made to capture, vk_shader.cpp make_vertex_module), each draw into
// its own part of one buffer, given out as the draws are recorded; at the break shaders/rt_capture.comp unprojects them into
// the same vertex buffer. At the lighting's first draw that reads the game's own occlusion image (occlusion_break: the
// game's programs that make it are left out, game_ao_dispatch) the slot's bottom-level structure is built from those vertices, with the
// count the extraction wrote where the device builds from a count of its own (accelerationStructureIndirectBuild), else
// over the whole capacity (the unused tail is NaN: inactive triangles); the top-level one holds that single instance; and
// shaders/rt_ao.comp darkens the colour target. Three slots alternate, as the replay's frames in flight do.
#include "vk_rt.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include <atomic>
#include <cstdio>
#include <string>

#include "rt_policy.h"
#include "vk_paths.h"          // (options_path: where the player's settings file is)
#include "rt_probe_policy.h"   // (invert: the camera's inverse)
#include "vk_draw.h"           // (descriptors_disturbed)
#include "vk_gprof.h"          // (RX_VK_PASS_TIMING: what the unprojection, the builds and the rays cost the GPU)
#include "vk_texture.h"
#include "shaders/rt_ao_comp_spv.h"
#include "shaders/rt_ao_filter_comp_spv.h"
#include "shaders/rt_ao_game_comp_spv.h"
#include "shaders/rt_ao_view_comp_spv.h"
#include "shaders/rt_capture_comp_spv.h"
#include "shaders/rt_extract_comp_spv.h"
#include "shaders/rt_gi_apply_comp_spv.h"
#include "shaders/rt_gi_filter_comp_spv.h"
#include "shaders/rt_keep_comp_spv.h"
#include "shaders/rt_lamp_comp_spv.h"
#include "shaders/rt_radiance_comp_spv.h"
#include "shaders/rt_shadow_mask_comp_spv.h"
#include "vk_work.h"   // (after the others: counts the commands that do GPU work, for full_barrier)

namespace mkwvk {

/// A row's line of the player's settings file (key: its name with the "="), read before the menu has loaded it, as
/// vk_draw.cpp's menu_env_on reads its rows': longshot_options.ini where the host says it is (vk_paths.h options_path).
/// 0: no file or no line
int option_row(const char* key) {
    int row = 0;
    const std::string ini = options_path();
    const size_t len = strlen(key);
    if (FILE* f = fopen(ini.c_str(), "r")) {
        char line[80];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, key, len)) row = atoi(line + len);
        fclose(f);
    }
    return row;
}

int rt_option() {
    static const int step = rt_policy::option_step(getenv("RX_VK_RTAO"), option_row("ray_traced_ao="));
    return step;
}

}   // namespace mkwvk

namespace mkwvk::rt {
namespace {

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    uint64_t address = 0, bytes = 0;
    void* map = nullptr;
};

struct ExtractPush {
    uint64_t records, vertices, counter;
    uint32_t words, lines, capacity, flags;
    uint32_t pad2[2];
    float inv_vp[16];
    float eye[3], reach;
};
static_assert(sizeof(ExtractPush) == 128 && offsetof(ExtractPush, inv_vp) == 48 && offsetof(ExtractPush, eye) == 112,
              "rt_extract.comp's push constants");

struct CapturePush {
    uint64_t captured, vertices, counter;
    uint32_t capacity, triangles, flags, pad;
    uint32_t pad2[2];
    float inv_vp[16];
    float eye[3], reach;
};
static_assert(sizeof(CapturePush) == 128 && offsetof(CapturePush, inv_vp) == 48 && offsetof(CapturePush, eye) == 112,
              "rt_capture.comp's push constants");

struct KeepPush {
    uint64_t captured, pool, table, results;
    uint32_t draws, triangles, flags, pad;
    float inv_vp[16];
    float eye[3], reach;
};
static_assert(sizeof(KeepPush) == 128 && offsetof(KeepPush, inv_vp) == 48 && offsetof(KeepPush, eye) == 112, "rt_keep.comp's push constants");

/// (RX_VK_RT_KEEP=measure, rt_policy.h keep_from) A piece of the kept world: what one draw of a frame draws, and its part of the pool
struct Piece {
    uint32_t first = 0, triangles = 0;
    uint64_t born = 0, seen = 0;   // the frames it was first and last drawn in
    bool written = false;          // the pool holds its triangles: a pass ran over the frame that was to write them
    uint32_t still = 0;            // frames in a row its draw captured what the pool holds
    float lo[3]{}, hi[3]{};        // its triangles' box, as last counted
    bool has_box = false;
    uint64_t vertices = 0;         // its draw's first vertex buffer: another level of detail of the same thing has it too
    uint64_t key = 0;
    bool gone = false;             // dropped: its part of the pool is another's to take
    uint64_t placed = 0;           // its draw's own block (VertexDraw::placed; 0: it is known by its order): the thing it is a piece of
};
/// What the measuring counted over the log's frames: triangles, summed over them, unless said
struct KeepCount {
    uint64_t frames = 0, draws = 0, all = 0;
    uint64_t still = 0, settling = 0, moved = 0, fresh = 0, unfollowed = 0;
    uint64_t pieces_fresh = 0;
    uint64_t fresh_most = 0, build_most = 0;   // the most in one frame: new pieces' triangles, and what is not still
    uint64_t fresh_over[3]{};                  // frames whose new pieces hold over 5,000, 20,000, 50,000 triangles
    uint64_t band[5]{};                        // compared pieces' triangles by how far they came back from their place (keep_band)
    uint64_t within = 0, over = 0;             // and by the tolerance
    uint64_t again = 0, again_moved = 0;       // of draws that are not the frame's first of what they draw
    uint64_t holes = 0;                        // triangles that are one in the capture or in the pool and not in the other
    uint64_t dropped_replaced = 0, dropped_hidden = 0, dropped_room = 0;   // of pieces dropped, by why (keep_drop)
    uint64_t returned = 0;                     // of pieces drawn again after they were dropped
    uint64_t by_order = 0;                     // of draws known by their order: the thing's block is another each frame, or it has none
};
/// What is known of an identity's draws (rt_policy.h kKeepOwnBlock): how many the frame has had and how many of them found
/// their piece, for how many frames in a row none did, and so whether the thing moves
struct KeepThing {
    uint64_t frame = ~0ull;
    uint32_t count = 0, hits = 0, dry = 0;
    bool moves = false;
};
/// A draw's entry is not the frame's first of what it draws; its piece moved and is written again
constexpr uint32_t kKeepAgain = 0x100, kKeepRewrite = 0x200;

/// The occlusion shaders' uniform block (std140: rt_ao.comp, rt_ao_filter.comp, rt_ao_game.comp, rt_ao_view.comp, and the
/// bounce's: rt_gi_filter.comp, rt_radiance.comp, rt_gi_apply.comp)
struct AoParams {
    float inv_vp[16], prev_vp[16];
    int32_t size[2], ao_size[2];
    int32_t rays;
    uint32_t frame;
    float radius, strength, bias;
    int32_t flags, scale, history;
    float sun[4];   // the direction toward the sun (world), and the tangent of the half angle its disc is seen under
    float shadow_reach, shadow_bias;
    int32_t shadow_rays;
    float shadow_strength;
    // the bounce light (rt_policy.h Bounce): the shaders that take no part in it declare the block without these
    float gi_reach, gi_gain;
    int32_t gi_rays, gi_history;   // rays a pixel (0: no bounce), frames blended at most (0: no last frames to blend with)
    float gi_shade;                // what a surface out of the sun looks like in the lit scene (rt_policy.h Looks)
    uint32_t gi_side;              // the first triangle of the side among the vertices (rt_policy.h side_triangles)
    float gi_bias, gi_most;        // the ray's start off the surface; the most a surface's light counts for
    uint32_t vertices[2];          // the structure's vertices, a device address: the triangle a ray met (its side)
    int32_t gi_view, gi_seen;      // the bounce alone is shown; the last frame's lit picture can be read
    float eye[4];                  // the eye's place (w 0: not known)
    float sunlit[4];               // what a surface in the sun looks like, for each unit it faces it; the share of it one outside the picture is given
    int32_t gi_size[2], gi_scale;  // the bounce's pictures, and the scene pixels a pixel of theirs stands for each way (rt_policy.h bounce_scale)
    float gi_reflects;             // the most a surface is taken to reflect (rt_policy.h Bounce::reflects)
    float shade_look[4];           // what a surface out of the sun looks like, in colour (0: not known); how far a surface's colour is taken against the place's (rt_policy.h Bounce::tint)
};
static_assert(offsetof(AoParams, gi_reflects) == 300, "shaders/rt_gi_apply.comp has it after gi_scale");
static_assert(sizeof(AoParams) == 320 && offsetof(AoParams, shade_look) == 304 && offsetof(AoParams, gi_size) == 288 && offsetof(AoParams, gi_scale) == 296 &&
                  offsetof(AoParams, prev_vp) == 64 && offsetof(AoParams, size) == 128 &&
                  offsetof(AoParams, rays) == 144 && offsetof(AoParams, history) == 172 && offsetof(AoParams, sun) == 176 &&
                  offsetof(AoParams, shadow_reach) == 192 && offsetof(AoParams, gi_reach) == 208 && offsetof(AoParams, gi_shade) == 224 &&
                  offsetof(AoParams, vertices) == 240 && offsetof(AoParams, eye) == 256 && offsetof(AoParams, sunlit) == 272,
              "the occlusion shaders' Params block");

/// An image of the occlusion's: its picture this frame, the last frame's, and the two the smoothing goes through
struct Image {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0, height = 0;
};

/// A camera block found this frame, by the target size it was drawn for (rt_probe_policy.h camera_block)
struct Camera {
    uint64_t address = 0;     // the uniform buffer it was read from
    uint32_t width = 0, height = 0;
    float inv_vp[16]{};       // its view-projection inverted (row major)
    float vp[16]{};           // and as it is (the next frame finds this frame's occlusion through it)
    float exact[16]{};        // a clip position's place from its x, y and w (rt_policy.h exact_unprojection: column major)
    bool is_exact = false;    // (the camera is a perspective one: it has one)
    float eye[3]{};           // the eye's place (rt_policy.h eye_of)
    float reach = 0.0f;       // how far from it a triangle's corners may be (0: the eye is not known, any distance)
};

/// Why a vertex draw into the scene is not captured
enum Left { kLeftUntested, kLeftTopology, kLeftProgram, kLeftCamera, kLeftLate, kLeftCount, kLeftFull, kLeftCutout, kLeftScan, kLeftReasons };

struct Slot {
    uint64_t frame = ~0ull;   // the frame recording into it
    uint32_t draws = 0;       // extraction dispatches this frame
    uint32_t late = 0;        // of them, after the AO ran (their triangles miss this frame's structure)
    uint32_t mesh_cutouts = 0;   // mesh draws of the prepass left out: their fragment stage can discard
    uint32_t lit_draws = 0, lit_indices = 0;   // the lit pass's opaque vertex draws into the scene that write depth: not captured, counted
    uint32_t captured = 0, captured_indices = 0;   // vertex draws transform feedback captured this frame, and their indices
    uint32_t capture_used = 0;                     // triangles of the capture given out to them
    uint32_t side_used = 0, side_draws = 0;        // of the side given out, to that many draws (rt_policy.h shadow_map_target)
    bool side_casters = false;                     // its side holds the casters, and is the opaque part (rt_policy.h casters_in_side)
    uint32_t side_cleared = 0;                     // triangles of the side its vertices may hold: cleared when its next frame begins
    uint32_t would_side = 0, would_all = 0;        // triangles of draws that are no caster's, and of all, whether or not the side took them
    uint32_t built_over = 0;                       // triangles its structure was built over (rt_policy.h build_triangles)
    uint32_t dirty = 0xFFFFFFFFu;                  // triangles of its vertices that may hold a frame's (all, at first): cleared when its next begins
    uint32_t mesh_seen = 0xFFFFFFFFu;              // the mesh draws' triangles of its last frame, read back when its next begins (none yet)
    Buffer peek;                                   // (that count, copied at the break)
    Buffer trust;                                  // the bounce's count of what the lit scene's sunlit and shaded pixels look like (rt_gi_apply.comp)
    uint64_t trust_frame = ~0ull;                  // (the frame it was counted in, until it is read: none)
    Buffer params;                                 // the occlusion shaders' uniform block, written at the break
    Buffer lamps;                                  // the lamps near the eye, as shaders/rt_lamp.comp's block (rt_policy.h nearest_lamps)
    uint32_t left[kLeftReasons]{};                 // vertex draws into the scene left out, by why (Left)
    bool depth_halved = false;                     // the captured positions' depth range (VertexDraw::depth_halved)
    uint64_t same_camera[8]{}, other_camera[8]{};  // uniform buffers found to hold the frame's camera, or another
    int n_same = 0, n_other = 0;
    bool built = false;       // the AO ran this frame
    bool reuse = false;       // this frame traces an earlier frame's structure: nothing is captured or built (Shape::every)
    Camera cameras[4];        // the frame's cameras, the scene's and any smaller target's
    int n_cameras = 0;
    struct Target {           // a colour target lit mesh draws went into this frame, with its depth
        Texture* color = nullptr;
        uint32_t level = 0, layer = 0;
        Texture* depth = nullptr;
        uint32_t depth_level = 0, depth_layer = 0, width = 0, height = 0;
        uint32_t draws = 0;
    } targets[4];
    int n_targets = 0;
    Buffer vertices, counter, blas_store, blas_scratch, tlas_store, tlas_scratch, instance;
    // (RX_VK_RT_KEEP=measure) the frame's captured draws as pieces: the table the pass reads and the counts it writes, and
    // for each draw its piece (0xFFFFFFFF: none), what its entry asked (with kKeepAgain, kKeepRewrite) and its triangles
    Buffer keep_table, keep_results;
    std::vector<uint32_t> keep_piece, keep_what, keep_size;
    uint32_t keep_n = 0, keep_triangles = 0;
    uint32_t keep_generation = 0;   // (the pieces they are of: State::keep_generation)
    bool keep_ran = false;          // the pass ran over them: the results are this frame's
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    uint64_t blas_address = 0;
};

struct State {
    std::mutex mu;
    rt_policy::Settings set;
    Slot slots[rt_policy::kSlots];
    bool slots_made = false;
    rt_policy::Shape shape;
    VkDescriptorSetLayout ao_set = VK_NULL_HANDLE, filter_set = VK_NULL_HANDLE, game_set = VK_NULL_HANDLE, view_set = VK_NULL_HANDLE;
    VkPipelineLayout ao_layout = VK_NULL_HANDLE, filter_layout = VK_NULL_HANDLE, game_layout = VK_NULL_HANDLE, view_layout = VK_NULL_HANDLE;
    VkPipelineLayout extract_layout = VK_NULL_HANDLE;
    VkPipeline ao_pipe = VK_NULL_HANDLE, filter_pipe = VK_NULL_HANDLE, game_pipe = VK_NULL_HANDLE, view_pipe = VK_NULL_HANDLE;
    // the game's own occlusion: the images its programs make it through this frame, the first by rt_policy.h's key
    const Texture* chain[8]{};
    int n_chain = 0;
    uint64_t chain_frame = ~0ull;      // the frame they are of
    uint32_t chain_width = 0, chain_height = 0;
    bool chain_skipped = false;        // its programs were left out this frame: the image holds nothing of this frame's until ours is written
    uint64_t game_ao_frame = ~0ull;    // the frame the ray-traced occlusion was last written into the game's image (none yet)
    uint64_t consumer_frame = ~0ull;   // the frame the lighting's first read of it was last answered (once a frame)
    const Image* shown = nullptr;      // the occlusion picture that was written, for the debug view
    // ray-traced sun shadows: the game's shadow mask (the lighting's draw that read the occlusion image drew into it)
    bool shadows = false;              // the Ray traced shadows row, or RX_VK_RT_SHADOWS
    rt_policy::Sun sun_set;            // RX_VK_RT_SHADOWS_SOFT, _REACH, _BIAS, _STRENGTH, _CHANNEL
    int shadow_check = 0;              // RX_VK_RT_SHADOWS_CHECK: a channel written as all shadow (1 to 4; 9: each in turn)
    // the lights the frame's shadow maps are drawn for, by where their light goes: the one with the most maps is the sun
    struct Light {
        float direction[3];
        uint32_t draws;
        const Texture* maps[8];   // the depth targets drawn for it this frame, and their layers
        uint32_t layers[8];
        uint32_t n_maps;
    } lights[4]{};
    int n_lights = 0;
    uint64_t lights_frame = ~0ull;
    uint64_t light_buffers[16]{};      // the uniform buffers read this frame, and which light each is (-1: none)
    int8_t light_of[16]{};
    int n_light_buffers = 0;
    float sun[3]{};                    // the direction toward the sun
    uint64_t sun_frame = ~0ull;        // the frame it was found in (none yet)
    float sun_told[3]{};               // the direction the log last named
    int told_sun = 0;
    VkDescriptorSetLayout shadow_set = VK_NULL_HANDLE;
    VkPipelineLayout shadow_layout = VK_NULL_HANDLE;
    VkPipeline shadow_pipe = VK_NULL_HANDLE;
    Texture* mask = nullptr;
    uint32_t mask_level = 0, mask_layer = 0;
    uint64_t mask_frame = ~0ull;       // the frame it is the mask of
    bool mask_done = false;            // its shadows were written this frame
    // ray-traced lamp shadows (rt_policy.h LampSet): the game's lamps as the frame's list has them, and their visibility
    rt_policy::LampSet lamp_set;       // RX_VK_RT_LAMPS and its switches
    std::vector<rt_policy::Lamp> lamps;    // the lamps followed (rt_policy.h lamps_follow): the list's, and those kept out of view
    std::vector<rt_policy::Lamp> listed;   // the frame's list as read
    uint64_t followed_frame = ~0ull;   // the frame the lamps were last followed in
    uint64_t lamps_frame = ~0ull;      // the frame the list was read in (none yet)
    Image lamp;                        // the lamps' visibility at each pixel, as the mask's pass reads it (shaders/rt_lamp.comp)
    uint64_t lamp_frame = ~0ull;       // the frame it was traced in
    uint32_t lamps_near = 0;           // (the lamps of the last pass, for the log)
    VkDescriptorSetLayout lamp_layout_set = VK_NULL_HANDLE;
    VkPipelineLayout lamp_layout = VK_NULL_HANDLE;
    VkPipeline lamp_pipe = VK_NULL_HANDLE;
    bool told_lamps = false;
    bool told_mask = false;
    bool told_chain = false, told_blank = false;
    // ray-traced bounce light (rt_policy.h Bounce)
    rt_policy::Bounce bounce;          // RX_VK_RTGI and its switches
    Image gi[2], gi_smooth[2];         // its picture, this frame's and the last one's in turns (as the occlusion's), and the two its smoothing goes through
    Image radiance;                    // the last lit scene, at their size: what a bounce ray's surface sends back
    uint64_t radiance_frame = ~0ull;   // the frame it is the scene of (none yet)
    const Image* shown_gi = nullptr;   // the frame's bounce, smoothed: what is added to the scene
    uint64_t applied_frame = ~0ull;    // the frame it was last added in (once a frame)
    rt_policy::Lighting lighting;      // the lit draws' lighting block, as last seen
    uint64_t block_frame = ~0ull;      // (the frame it was seen in: none yet)
    VkDescriptorSetLayout apply_set = VK_NULL_HANDLE;
    VkPipelineLayout apply_layout = VK_NULL_HANDLE;
    VkPipeline gi_filter_pipe = VK_NULL_HANDLE, radiance_pipe = VK_NULL_HANDLE, apply_pipe = VK_NULL_HANDLE;
    rt_policy::Looks looks;            // what the lit scene's sunlit and shaded pixels look like (the counts, blended)
    uint32_t looks_counts[16]{};       // (the last count read: rt_policy.h kLooksWords of them)
    float enclosed = 0.0f;             // how enclosed the place is found to be (rt_policy.h enclosed_of, blended)
    uint32_t enclosed_claims = 0;      // (the readings that said something since the last load)
    float gain_now = 0.0f;             // the frame's gain: the one asked for, times the indoor strength as far as that
    bool told_block = false, told_not_block = false, told_bounce = false, told_scene = false;
    uint64_t bounce_frames = 0;        // frames it was added in
    VkPipeline extract_pipe = VK_NULL_HANDLE, capture_pipe = VK_NULL_HANDLE;
    // the occlusion's picture: this frame's and the last one's take turns (one for all frames, as the capture: a frame's
    // break reads the one before's in the queue's order), and the two the smoothing goes across and down through
    Image history[2], smooth[2];
    int structure = 0;               // the slot whose structures were built last
    uint64_t structure_frame = ~0ull;   // in that frame (none yet)
    int latest = 0;                  // the history image the last pass wrote
    uint64_t history_frame = ~0ull;  // the frame it was written in (none yet)
    float history_vp[16]{};          // that frame's view-projection (row major)
    struct Dead {
        Image image;
        uint64_t frame;
    };
    std::vector<Dead> dead;          // images of another size, until the frames that may read them are done
    VkSampler point = VK_NULL_HANDLE;
    // the vertex draws' capture: clip positions, 48 bytes a triangle. One for all frames: a frame's capture is read by that
    // frame's own break, in the queue's order
    Buffer capture;
    uint64_t capture_dirty = 0;   // its bytes given out since they were last cleared (a strip with restarts leaves part of its own unwritten)
    bool vertex = true, capture_made = false;   // RX_VK_RTAO_VERTEX; the buffers are there
    bool cutouts = false;                       // RX_VK_RTAO_CUTOUTS: the draws that can discard are kept in the structure
    int cutouts_check = 0;                      // RX_VK_RTAO_CUTOUTS_CHECK: kept and left out in turns of that many frames
    rt_policy::Scan scan;                       // RX_VK_RTAO_SCAN: a group of the vertex draws alone in the structure, in turns
    // what the game lets cast a shadow: the vertex buffers its shadow maps' draws drew, and the frame each was last drawn in
    std::unordered_map<uint64_t, uint64_t> casters;
    bool follow = true, casters_full = false;   // RX_VK_RT_SHADOWS_CASTERS; the list was full once and started again
    uint64_t capture_side_dirty = 0;            // the side's bytes of the capture given out since they were last cleared
    uint32_t last_would_side = 0, last_would_all = 0, last_side_used = 0, last_side_draws = 0;   // (a finished frame's)
    bool trusted = false;                       // the casters known are the scene's (rt_policy.h casters_trusted, steady)
    uint32_t last_mesh_cutouts = 0;             // (a finished frame's mesh draws left out as cutouts)
    float reach = 1000.0f;                      // RX_VK_RTAO_REACH
    bool exact = true, told_exact = false;      // RX_VK_RTAO_EXACT: the triangles placed from clip x, y and w (rt_policy.h exact_unprojection)
    int exact_check = 0;                        // RX_VK_RTAO_EXACT_CHECK: that and the whole inverse in turns of that many frames
    // the kept world, measured (rt_policy.h keep_from): the pool of the pieces' triangles, the pieces by their key, how
    // many draws of each thing the frame has had so far, and the counts for the log
    int keep = 0;                 // RX_VK_RT_KEEP
    uint32_t keep_room = 0;       // RX_VK_RT_KEEP_TRIANGLES
    bool keep_made = false;
    Buffer pool;
    uint32_t pool_used = 0;
    std::vector<Piece> pieces;
    std::unordered_map<uint64_t, uint32_t> piece_of, keep_nth;
    std::unordered_map<uint64_t, KeepThing> keep_things;
    std::unordered_map<uint64_t, uint64_t> keep_blocks;   // the draws' own blocks, and the frame each was last drawn with
    uint32_t keep_generation = 0;         // (counts the times the pieces were forgotten)
    uint64_t keep_pass_frame = ~0ull;     // the frame the pass last ran in (none yet)
    uint64_t keep_past_table = 0;         // draws the table had no room for
    std::unordered_map<uint32_t, std::vector<uint32_t>> keep_free;   // dropped pieces' parts of the pool, by their triangles
    std::unordered_set<uint64_t> keep_dropped;                       // the keys of pieces that were dropped
    uint64_t keep_live = 0;               // the triangles of the pieces that are not dropped
    float keep_vp[16]{};                  // the camera of the last pass (which pieces are in view)
    bool keep_told = false;
    KeepCount keep_count;
    VkPipeline keep_pipe = VK_NULL_HANDLE;
    Slot::Target scene{};       // the last frame's scene: this frame's, once it draws into it (begin_frame)
    bool has_scene = false;
    bool tried = false, failed = false;
    std::unordered_map<VkImage, VkImageView> depth_views, scene_views, game_views, mask_views;
    uint64_t views_gen = 0;
    const char* reason = nullptr;
    bool told = false, told_native = false, told_camera = false, told_geometry = false, told_targets = false;
    uint64_t frames = 0;
    uint32_t last_draws = 0, last_late = 0;   // (a finished frame's: its lit mesh draws, and those after its AO ran)
    uint32_t last_lit = 0, last_lit_indices = 0;   // (and its lit pass's opaque vertex draws, and their indices)
    uint32_t last_captured = 0, last_captured_indices = 0, last_left[kLeftReasons]{};   // (and its vertex draws captured, and left out)
};
State& st() {
    static State s;
    s.set = [] {
        static const rt_policy::Settings v =
            rt_policy::settings_from(getenv("RX_VK_RTAO_RADIUS"), getenv("RX_VK_RTAO_STRENGTH"), getenv("RX_VK_RTAO_BIAS"),
                                     getenv("RX_VK_RTAO_TRIANGLES"), getenv("RX_VK_RTAO_DEBUG"));
        return v;
    }();
    static const rt_policy::Shape shape = [] {   // (the row's step, 1 Low to 4 Ultra, unless the run names one)
        const char* quality = getenv("RX_VK_RTAO_QUALITY");
        const char row[2] = {(char)('0' + std::clamp(rt_option(), 0, 4)), 0};
        return rt_policy::shape_from(quality && *quality ? quality : row, getenv("RX_VK_RTAO_RAYS"), getenv("RX_VK_RTAO_SCALE"),
                                     getenv("RX_VK_RTAO_DENOISE"), getenv("RX_VK_RTAO_HISTORY"), getenv("RX_VK_RTAO_BUILD_EVERY"));
    }();
    s.shape = shape;
    static const bool vertex = rt_policy::vertex_capture_from(getenv("RX_VK_RTAO_VERTEX"));
    static const float reach = rt_policy::reach_from(getenv("RX_VK_RTAO_REACH"));
    s.vertex = vertex, s.reach = reach;
    static const bool cutouts = rt_policy::cutouts_kept(getenv("RX_VK_RTAO_CUTOUTS"));
    static const int cutouts_check = rt_policy::cutouts_check(getenv("RX_VK_RTAO_CUTOUTS_CHECK"));
    s.cutouts = cutouts, s.cutouts_check = cutouts_check;
    static const rt_policy::Scan scan = rt_policy::scan_from(getenv("RX_VK_RTAO_SCAN"));
    s.scan = scan;
    static const bool follow = rt_policy::casters_followed(getenv("RX_VK_RT_SHADOWS_CASTERS"));
    s.follow = follow;
    static const bool shadows = rt_policy::shadows_from(getenv("RX_VK_RT_SHADOWS"), option_row("ray_traced_shadows="));
    static const rt_policy::Sun sun = rt_policy::sun_from(getenv("RX_VK_RT_SHADOWS_SOFT"), getenv("RX_VK_RT_SHADOWS_REACH"),
                                                         getenv("RX_VK_RT_SHADOWS_BIAS"), getenv("RX_VK_RT_SHADOWS_STRENGTH"),
                                                         getenv("RX_VK_RT_SHADOWS_CHANNEL"));
    static const int check = getenv("RX_VK_RT_SHADOWS_CHECK") ? atoi(getenv("RX_VK_RT_SHADOWS_CHECK")) : 0;
    s.shadows = shadows, s.sun_set = sun, s.shadow_check = check;
    static const rt_policy::LampSet lamp_set =
        rt_policy::lampset_from(getenv("RX_VK_RT_LAMPS"), getenv("RX_VK_RT_LAMPS_FAIRY"), getenv("RX_VK_RT_LAMPS_CHECK"),
                                getenv("RX_VK_RT_LAMPS_REACH"), getenv("RX_VK_RT_LAMPS_HOUSING"), getenv("RX_VK_RT_LAMPS_CHANNEL"));
    s.lamp_set = lamp_set;
    static const rt_policy::Bounce bounce =
        rt_policy::bounce_from(getenv("RX_VK_RTGI"), option_row("ray_traced_gi="), getenv("RX_VK_RTGI_GAIN"), getenv("RX_VK_RTGI_REACH"),
                               getenv("RX_VK_RTGI_MOST"), getenv("RX_VK_RTGI_UNSEEN"), getenv("RX_VK_RTGI_HISTORY"),
                               getenv("RX_VK_RTGI_VIEW"), getenv("RX_VK_RTGI_CHECK"), getenv("RX_VK_RTGI_INDOOR"), getenv("RX_VK_RTGI_SCALE"),
                               getenv("RX_VK_RTGI_TINT"), getenv("RX_VK_RTGI_REFLECTS"));
    s.bounce = bounce;
    static const int keep = rt_policy::keep_from(getenv("RX_VK_RT_KEEP"));
    static const uint32_t keep_room = rt_policy::keep_triangles(getenv("RX_VK_RT_KEEP_TRIANGLES"));
    s.keep = keep, s.keep_room = keep_room;
    static const bool exact = rt_policy::exact_from(getenv("RX_VK_RTAO_EXACT"));
    static const int exact_check = rt_policy::exact_check(getenv("RX_VK_RTAO_EXACT_CHECK"));
    s.exact = exact, s.exact_check = exact_check;
    return s;
}

bool fail(const char* why) {   // (why, when it changes)
    State& s = st();
    if (why != s.reason) logf("vk: rtao: none (%s)", why), s.reason = why;
    return false;
}

/// The device can trace: the extensions and features were enabled (vk_main.cpp, with RX_VK_RTAO), and the functions loaded
bool device_ready() {
    return dev.accel_struct && dev.ray_query && dev.push_descriptor && vkCmdPushDescriptorSetKHR && vkCreateAccelerationStructureKHR &&
           vkCmdBuildAccelerationStructuresKHR && vkGetAccelerationStructureBuildSizesKHR && vkGetAccelerationStructureDeviceAddressKHR;
}

uint64_t address_of(VkBuffer b) {
    VkBufferDeviceAddressInfo info{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    info.buffer = b;
    return vkGetBufferDeviceAddress(dev.device, &info);
}

bool make_buffer(Buffer& b, uint64_t bytes, VkBufferUsageFlags usage, bool host) {
    if (host) {
        if (!create_buffer(bytes, usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, true, b.buffer, b.memory, &b.map)) return false;
    } else if (!create_device_buffer(bytes, usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, b.buffer, b.memory)) {
        return false;
    }
    b.bytes = bytes;
    b.address = address_of(b.buffer);
    return b.address != 0;
}

/// The device can capture the vertex draws' positions too (transform feedback, enabled with the ray tracing's extensions)
bool capture_ready() {
    return dev.transform_feedback && vkCmdBindTransformFeedbackBuffersEXT && vkCmdBeginTransformFeedbackEXT && vkCmdEndTransformFeedbackEXT;
}

/// Before a command vk_work.h does not route (the builds, transform feedback): what the recorder holds reaches the command
/// buffer first (RX_VK_RECORDER; nothing when it is off)
void direct(void) { ::mkwvk::rec::boundary(::mkwvk::rec::B_DIRECT); }

/// The geometry of a slot's bottom-level structure: the frame's triangles, as the build reads them
VkAccelerationStructureGeometryKHR blas_geometry(const Slot& sl, uint32_t capacity) {
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    auto& t = g.geometry.triangles;
    t.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    t.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    t.vertexData.deviceAddress = sl.vertices.address;
    t.vertexStride = 12;
    t.maxVertex = capacity * 3 - 1;
    t.indexType = VK_INDEX_TYPE_NONE_KHR;
    return g;
}
/// And its side: the triangles after the capacity's, of what the game lets cast no shadow. Not opaque, so a ray toward the
/// sun or a lamp can leave them out (gl_RayFlagsCullNoOpaqueEXT) while the others take them as opaque
/// (gl_RayFlagsOpaqueEXT). A frame whose side holds the casters has the two the other way round (Slot::side_casters)
VkAccelerationStructureGeometryKHR blas_side_geometry(const Slot& sl, uint32_t capacity) {
    VkAccelerationStructureGeometryKHR g = blas_geometry(sl, rt_policy::side_triangles(capacity));
    g.flags = 0;
    g.geometry.triangles.vertexData.deviceAddress = sl.vertices.address + (uint64_t)capacity * 36;
    return g;
}
VkAccelerationStructureGeometryKHR tlas_geometry(const Slot& sl) {
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    g.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    g.geometry.instances.data.deviceAddress = sl.instance.address;
    return g;
}

/// One slot's buffers and structures, once: the capacity's vertices, the count, the structures and their scratch, the instance
bool make_slot(Slot& sl, uint32_t capacity) {
    const VkBufferUsageFlags input = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    const uint32_t side = rt_policy::side_triangles(capacity);   // (the side's vertices after the capacity's)
    if (!make_buffer(sl.vertices, ((uint64_t)capacity + side) * 9 * 4,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | input, false))
        return false;
    // (two counts, each a VkAccelerationStructureBuildRangeInfoKHR's first word: the triangles, then the side's)
    if (!make_buffer(sl.counter, 32,
                     VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT,
                     false))
        return false;
    // the bottom level
    const VkAccelerationStructureGeometryKHR bg[2] = {blas_geometry(sl, capacity), blas_side_geometry(sl, capacity)};
    VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bi.geometryCount = 2, bi.pGeometries = bg;
    const uint32_t most[2] = {capacity, side};
    VkAccelerationStructureBuildSizesInfoKHR bs{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, most, &bs);
    if (!make_buffer(sl.params, 512, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true) || !sl.params.map) return false;
    if (!make_buffer(sl.lamps, 1024, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true) || !sl.lamps.map) return false;
    if (!make_buffer(sl.peek, 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true) || !sl.peek.map) return false;
    if (!make_buffer(sl.trust, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true) || !sl.trust.map) return false;
    std::memset(sl.peek.map, 0xff, 16);   // (no count yet)
    flush_mapped(sl.peek.memory, 16);
    if (!make_buffer(sl.blas_store, bs.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false)) return false;
    if (!make_buffer(sl.blas_scratch, bs.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) return false;
    VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    ci.buffer = sl.blas_store.buffer, ci.size = bs.accelerationStructureSize, ci.type = bi.type;
    if (vkCreateAccelerationStructureKHR(dev.device, &ci, nullptr, &sl.blas) != VK_SUCCESS) return false;
    VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    ai.accelerationStructure = sl.blas;
    sl.blas_address = vkGetAccelerationStructureDeviceAddressKHR(dev.device, &ai);
    // the instance, written once
    if (!make_buffer(sl.instance, sizeof(VkAccelerationStructureInstanceKHR), input, true) || !sl.instance.map) return false;
    VkAccelerationStructureInstanceKHR inst{};
    inst.transform.matrix[0][0] = inst.transform.matrix[1][1] = inst.transform.matrix[2][2] = 1.0f;
    inst.mask = 0xff;
    inst.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    inst.accelerationStructureReference = sl.blas_address;
    std::memcpy(sl.instance.map, &inst, sizeof inst);
    flush_mapped(sl.instance.memory, sizeof inst);
    // the top level
    VkAccelerationStructureGeometryKHR tg = tlas_geometry(sl);
    VkAccelerationStructureBuildGeometryInfoKHR ti{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    ti.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    ti.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    ti.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    ti.geometryCount = 1, ti.pGeometries = &tg;
    const uint32_t one = 1;
    VkAccelerationStructureBuildSizesInfoKHR ts{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(dev.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &ti, &one, &ts);
    if (!make_buffer(sl.tlas_store, ts.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false)) return false;
    if (!make_buffer(sl.tlas_scratch, ts.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) return false;
    VkAccelerationStructureCreateInfoKHR tc{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    tc.buffer = sl.tlas_store.buffer, tc.size = ts.accelerationStructureSize, tc.type = ti.type;
    return vkCreateAccelerationStructureKHR(dev.device, &tc, nullptr, &sl.tlas) == VK_SUCCESS;
}

bool make_pipelines(State& s) {
    if (s.ao_pipe && s.extract_pipe) return true;
    if (s.tried) return false;
    s.tried = true;
    // the occlusion's passes, each with a pushed set whose binding 0 is the uniform block. The rays: the depth, the last
    // frame's occlusion, this frame's as a storage image, the top-level structure. The smoothing: one occlusion image
    // sampled, one written, and the direction pushed. Into the game's image: the occlusion, the image as R8. The debug
    // view: the depth, the occlusion, the scene as R32UI. The rays' set has the bounce's three after the structure: the
    // last lit scene, the bounce's history, this frame's bounce as a storage image. The bounce's smoothing takes the
    // sun's shadows' layout (the occlusion's picture, the bounce, the bounce written, the step pushed), the scene kept
    // for the next frame the game image's (the scene as R32UI sampled, the picture written), and its adding one of its
    // own: the depth, the occlusion, the bounce, the scene as R32UI
    const auto layout_of = [&](const VkDescriptorType* types, uint32_t n, uint32_t push_bytes, VkDescriptorSetLayout& set,
                               VkPipelineLayout& layout) {
        VkDescriptorSetLayoutBinding b[8]{};
        for (uint32_t i = 0; i < n; i++) b[i] = {i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
        li.bindingCount = n, li.pBindings = b;
        if (vkCreateDescriptorSetLayout(dev.device, &li, nullptr, &set) != VK_SUCCESS) return false;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pi.setLayoutCount = 1, pi.pSetLayouts = &set;
        if (push_bytes) pi.pushConstantRangeCount = 1, pi.pPushConstantRanges = &range;
        return vkCreatePipelineLayout(dev.device, &pi, nullptr, &layout) == VK_SUCCESS;
    };
    const VkDescriptorType ubo = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType stored = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, structure = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    const VkDescriptorType rays[] = {ubo, sampled, sampled, stored, structure, sampled, sampled, stored}, smoothing[] = {ubo, sampled, stored};
    const VkDescriptorType into[] = {ubo, sampled, stored}, view[] = {ubo, sampled, sampled, stored};
    const VkDescriptorType adding[] = {ubo, sampled, sampled, sampled, stored, sampled};   // (the last: the game's shadow mask)
    const VkDescriptorType lamp_rays[] = {ubo, sampled, structure, stored, ubo};   // (the depth, the structure, the lamps' picture, the lamps)
    if (!layout_of(rays, 8, 0, s.ao_set, s.ao_layout) || !layout_of(smoothing, 3, 8, s.filter_set, s.filter_layout) ||
        !layout_of(into, 3, 0, s.game_set, s.game_layout) || !layout_of(view, 4, 0, s.view_set, s.view_layout) ||
        !layout_of(view, 4, 8, s.shadow_set, s.shadow_layout) ||   // (the sun's shadows into the mask: the view's bindings, the mask as RGBA8)
        !layout_of(adding, 6, 16, s.apply_set, s.apply_layout) ||   // (and the address of its count pushed)
        !layout_of(lamp_rays, 5, 0, s.lamp_layout_set, s.lamp_layout))
        return false;
    const VkPushConstantRange epr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ExtractPush)};
    VkPipelineLayoutCreateInfo ei{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    ei.pushConstantRangeCount = 1, ei.pPushConstantRanges = &epr;
    if (vkCreatePipelineLayout(dev.device, &ei, nullptr, &s.extract_layout) != VK_SUCCESS) return false;
    const auto make = [&](const uint32_t* code, size_t bytes, VkPipelineLayout layout, VkPipeline& out, const char* name) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = bytes, mi.pCode = code;
        VkShaderModule m = VK_NULL_HANDLE;
        if (vkCreateShaderModule(dev.device, &mi, nullptr, &m) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", nullptr};
        ci.layout = layout;
        const VkResult r = vkCreateComputePipelines(dev.device, VK_NULL_HANDLE, 1, &ci, nullptr, &out);
        vkDestroyShaderModule(dev.device, m, nullptr);
        if (r != VK_SUCCESS) logf("vk: rtao: %s's pipeline was not made (%d)", name, (int)r), out = VK_NULL_HANDLE;
        return r == VK_SUCCESS;
    };
    if (!make(RT_AO_COMP_SPV, sizeof RT_AO_COMP_SPV, s.ao_layout, s.ao_pipe, "rt_ao.comp")) return false;
    if (!make(RT_AO_FILTER_COMP_SPV, sizeof RT_AO_FILTER_COMP_SPV, s.filter_layout, s.filter_pipe, "rt_ao_filter.comp")) return false;
    if (!make(RT_AO_GAME_COMP_SPV, sizeof RT_AO_GAME_COMP_SPV, s.game_layout, s.game_pipe, "rt_ao_game.comp")) return false;
    if (!make(RT_AO_VIEW_COMP_SPV, sizeof RT_AO_VIEW_COMP_SPV, s.view_layout, s.view_pipe, "rt_ao_view.comp")) return false;
    if (!make(RT_SHADOW_MASK_COMP_SPV, sizeof RT_SHADOW_MASK_COMP_SPV, s.shadow_layout, s.shadow_pipe, "rt_shadow_mask.comp")) return false;
    if (!make(RT_LAMP_COMP_SPV, sizeof RT_LAMP_COMP_SPV, s.lamp_layout, s.lamp_pipe, "rt_lamp.comp")) return false;
    if (!make(RT_GI_FILTER_COMP_SPV, sizeof RT_GI_FILTER_COMP_SPV, s.shadow_layout, s.gi_filter_pipe, "rt_gi_filter.comp")) return false;
    if (!make(RT_RADIANCE_COMP_SPV, sizeof RT_RADIANCE_COMP_SPV, s.game_layout, s.radiance_pipe, "rt_radiance.comp")) return false;
    if (!make(RT_GI_APPLY_COMP_SPV, sizeof RT_GI_APPLY_COMP_SPV, s.apply_layout, s.apply_pipe, "rt_gi_apply.comp")) return false;
    if (!make(RT_EXTRACT_COMP_SPV, sizeof RT_EXTRACT_COMP_SPV, s.extract_layout, s.extract_pipe, "rt_extract.comp")) return false;
    // (the capture's unprojection takes push constants of the extraction's size: one layout)
    if (!make(RT_CAPTURE_COMP_SPV, sizeof RT_CAPTURE_COMP_SPV, s.extract_layout, s.capture_pipe, "rt_capture.comp")) return false;
    // (and the kept world's measuring, when asked for: without its pipeline it is not run)
    if (s.keep) make(RT_KEEP_COMP_SPV, sizeof RT_KEEP_COMP_SPV, s.extract_layout, s.keep_pipe, "rt_keep.comp");
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return vkCreateSampler(dev.device, &si, nullptr, &s.point) == VK_SUCCESS;
}

struct Slot;
void keep_blank(Slot& sl, uint32_t draws);

bool slots_ready(State& s) {
    if (s.slots_made) return true;
    if (s.failed) return false;
    for (Slot& sl : s.slots)
        if (!make_slot(sl, s.set.triangles)) {
            s.failed = true;
            return fail("its buffers or acceleration structures were not made");
        }
    s.slots_made = true;
    if (s.vertex && capture_ready()) {   // (the vertex draws' capture: without it the structure is the mesh draws')
        s.capture_made = make_buffer(s.capture,
                                     ((uint64_t)s.set.triangles + rt_policy::side_triangles(s.set.triangles)) * 3 * rt_policy::kCaptureBytes,
                                     VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                     false);
        s.capture_dirty = s.capture_made ? s.capture.bytes : 0;   // (all of it cleared before its first frame)
        if (!s.capture_made) logf("vk: rtao: the vertex draws' capture buffers were not made: the structure holds the mesh draws only");
    }
    if (s.keep && s.capture_made && s.keep_pipe) {   // (the kept world, measured: the pool, and each slot's table and results)
        bool made = make_buffer(s.pool, (uint64_t)s.keep_room * 36, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
        for (Slot& sl : s.slots) {
            made = made && make_buffer(sl.keep_table, (uint64_t)(rt_policy::kKeepDraws + 1) * rt_policy::kKeepEntryWords * 4,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) && sl.keep_table.map;
            made = made && make_buffer(sl.keep_results, (uint64_t)rt_policy::kKeepDraws * rt_policy::kKeepResultWords * 4,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true) && sl.keep_results.map;
            if (!made) break;
            sl.keep_piece.assign(rt_policy::kKeepDraws, 0xFFFFFFFFu), sl.keep_what.assign(rt_policy::kKeepDraws, 0);
            sl.keep_size.assign(rt_policy::kKeepDraws, 0);
            keep_blank(sl, rt_policy::kKeepDraws);
        }
        s.keep_made = made;
        logf(made ? "vk: rt keep: measuring which of a frame's captured draws hold still (RX_VK_RT_KEEP): a pool of %u triangles; "
                    "nothing of it reaches the structure or the picture"
                  : "vk: rt keep: its buffers were not made (%u triangles asked): nothing is measured",
             s.keep_room);
    }
    return true;
}

/// The occlusion's four images at that size, and with the bounce light its five (cleared to no light), made again when the
/// size changes (the old ones freed once no frame in flight can read them), cleared to no occlusion and no surface.
/// fresh: they were made now, and hold no history. The bounce's five have a size of their own (rt_policy.h bounce_scale)
bool make_images(State& s, VkCommandBuffer cmd, uint32_t ao_width, uint32_t ao_height, uint32_t gi_width, uint32_t gi_height, uint64_t now, bool& fresh) {
    for (size_t i = 0; i < s.dead.size();) {
        if (now - s.dead[i].frame > 8) {
            vkDestroyImageView(dev.device, s.dead[i].image.view, nullptr);
            destroy_image(s.dead[i].image.image, s.dead[i].image.memory);
            s.dead[i] = s.dead.back();
            s.dead.pop_back();
        } else {
            i++;
        }
    }
    // (the occlusion's four, cleared to none; then the bounce's five and the lamps' visibility, cleared to 0)
    Image* all[10] = {&s.history[0], &s.history[1], &s.smooth[0], &s.smooth[1], &s.gi[0], &s.gi[1], &s.gi_smooth[0], &s.gi_smooth[1], &s.radiance};
    const size_t n_occlusion = 4;
    size_t n_all = s.bounce.on ? 9 : n_occlusion;
    if (s.lamp_set.on) all[n_all++] = &s.lamp;
    fresh = false;
    for (size_t k = 0; k < n_all; k++) {
        Image* im = all[k];
        const bool bounces = s.bounce.on && k >= n_occlusion && k < 9;   // (without the bounce the lamps' stands there)
        const uint32_t width = bounces ? gi_width : ao_width, height = bounces ? gi_height : ao_height;
        if (im->image && im->width == width && im->height == height) continue;
        if (im->image) s.dead.push_back({*im, now});
        *im = {};
        VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ic.imageType = VK_IMAGE_TYPE_2D, ic.format = VK_FORMAT_R16G16B16A16_SFLOAT, ic.extent = {width, height, 1};
        ic.mipLevels = 1, ic.arrayLayers = 1, ic.samples = VK_SAMPLE_COUNT_1_BIT, ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image(ic, im->image, im->memory)) return *im = {}, false;
        VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vc.image = im->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = ic.format;
        vc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev.device, &vc, nullptr, &im->view) != VK_SUCCESS) {
            destroy_image(im->image, im->memory);
            return *im = {}, false;
        }
        im->width = width, im->height = height;
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};   // (UNDEFINED -> GENERAL, once)
        b.srcStageMask = VK_PIPELINE_STAGE_2_NONE, b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = im->image, b.subresourceRange = vc.subresourceRange;
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.imageMemoryBarrierCount = 1, di.pImageMemoryBarriers = &b;
        vkCmdPipelineBarrier2(cmd, &di);
        const VkClearColorValue none{{k < n_occlusion ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f}};
        vkCmdClearColorImage(cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &vc.subresourceRange);
        fresh = true;
    }
    if (fresh) s.radiance_frame = ~0ull, s.shown_gi = nullptr;   // (no lit scene kept at this size yet)
    if (fresh) full_barrier(cmd, "rtao: the occlusion's images made");
    return true;
}

/// Views of the targets' images: the depth to sample, the colour as R32UI; dropped when a texture was destroyed
VkImageView view_of(State& s, std::unordered_map<VkImage, VkImageView>& views, Texture* t, VkFormat format, VkImageAspectFlags aspect,
                    uint32_t level, uint32_t layer) {
    const uint64_t gen = texture_destroy_generation();
    if (gen != s.views_gen) {
        for (auto& [image, view] : s.depth_views) vkDestroyImageView(dev.device, view, nullptr);   // (the frames in flight are
        for (auto& [image, view] : s.scene_views) vkDestroyImageView(dev.device, view, nullptr);   // waited for before a destroy)
        for (auto& [image, view] : s.game_views) vkDestroyImageView(dev.device, view, nullptr);
        for (auto& [image, view] : s.mask_views) vkDestroyImageView(dev.device, view, nullptr);
        s.depth_views.clear(), s.scene_views.clear(), s.game_views.clear(), s.mask_views.clear();
        s.views_gen = gen;
    }
    if (auto it = views.find(t->image); it != views.end()) return it->second;
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vc.image = t->image, vc.viewType = VK_IMAGE_VIEW_TYPE_2D, vc.format = format;
    vc.subresourceRange = {aspect, level, 1, layer, 1};
    VkImageView v = VK_NULL_HANDLE;
    if (vkCreateImageView(dev.device, &vc, nullptr, &v) != VK_SUCCESS) v = VK_NULL_HANDLE;
    views[t->image] = v;
    return v;
}

/// The slot's camera for a target size, found this frame (nullptr: none yet)
const Camera* camera_of_size(const Slot& sl, uint32_t width, uint32_t height) {
    for (int i = 0; i < sl.n_cameras; i++)
        if (sl.cameras[i].width == width && sl.cameras[i].height == height) return &sl.cameras[i];
    return nullptr;
}

/// The draw's camera: the one already found this frame for its target size, else read from the uniform buffers it names, as the
/// game wrote them for this submit (the block names the target's size, so a block of another pass is not taken). nullptr: none
const Camera* camera_for(State& s, Slot& sl, uint32_t width, uint32_t height, const uint64_t* cameras, int n_cameras) {
    if (const Camera* c = camera_of_size(sl, width, height)) return c;
    float block[rt_probe::kCameraBytes / 4], vp[16], inv[16];
    for (int i = 0; i < n_cameras && i < 8; i++) {
        if (!cameras[i] || !memory_read_as_submitted(cameras[i], block, sizeof block)) continue;
        if (!rt_probe::camera_block(block, width, height, vp) || !rt_probe::invert(vp, inv)) continue;
        if (sl.n_cameras >= 4) break;
        Camera& c = sl.cameras[sl.n_cameras++];
        c.address = cameras[i], c.width = width, c.height = height;
        std::memcpy(c.inv_vp, inv, sizeof inv), std::memcpy(c.vp, vp, sizeof vp);
        c.reach = rt_policy::eye_of(inv, c.eye) ? s.reach : 0.0f;
        c.is_exact = rt_policy::exact_now(s.exact, s.exact_check, texture_frame_no()) && rt_policy::exact_unprojection(vp, c.exact);
        return &c;
    }
    if (!s.told_camera) {
        s.told_camera = true;
        logf("vk: rtao: a draw into a %ux%u target names no camera block of that size: its triangles are left out", width, height);
    }
    return nullptr;
}

/// A vertex draw sees the scene through the frame's camera: one of the uniform buffers it names is the camera's own, or holds
/// the same view-projection (a pass's copy of the block). A sky or an inset drawn through another camera does not, and its
/// positions would unproject to nowhere it is. Each buffer is read once a frame
bool same_camera(Slot& sl, const Camera& cam, const VertexDraw& v) {
    for (int i = 0; i < v.n_cameras && i < 8; i++) {
        if (v.cameras[i] == cam.address) return true;
        for (int k = 0; k < sl.n_same; k++)
            if (sl.same_camera[k] == v.cameras[i]) return true;
    }
    float block[rt_probe::kCameraBytes / 4], vp[16], inv[16];
    for (int i = 0; i < v.n_cameras && i < 8; i++) {
        bool other = false;
        for (int k = 0; k < sl.n_other; k++) other |= sl.other_camera[k] == v.cameras[i];
        if (other || !v.cameras[i]) continue;
        bool same = memory_read_as_submitted(v.cameras[i], block, sizeof block) && rt_probe::camera_block(block, v.width, v.height, vp) &&
                    rt_probe::invert(vp, inv);
        for (int k = 0; same && k < 16; k++) same = std::fabs(inv[k] - cam.inv_vp[k]) <= 1e-4f * (1.0f + std::fabs(cam.inv_vp[k]));
        if (same) {
            if (sl.n_same < 8) sl.same_camera[sl.n_same++] = v.cameras[i];
            return true;
        }
        if (sl.n_other < 8) sl.other_camera[sl.n_other++] = v.cameras[i];
    }
    return false;
}

/// The slot's target with the most opaque draws this frame (nullptr: none)
const Slot::Target* scene_of(const Slot& sl) {
    const Slot::Target* best = nullptr;
    for (int i = 0; i < sl.n_targets; i++)
        if (!best || sl.targets[i].draws > best->draws) best = &sl.targets[i];
    return best;
}
/// The frame's scene: the last frame's scene target, once this frame drew into it (the vertex draws are captured from the
/// frame's first, before its own draws could say which target the most go into); with no last frame, the target with the most
/// draws so far
const Slot::Target* scene_now(const State& s, const Slot& sl) {
    if (!s.has_scene) return scene_of(sl);
    for (int i = 0; i < sl.n_targets; i++)
        if (sl.targets[i].color == s.scene.color && sl.targets[i].width == s.scene.width && sl.targets[i].height == s.scene.height)
            return &sl.targets[i];
    return nullptr;
}

/// (RX_VK_RT_KEEP=measure) A slot's results as the pass is to find them: nothing counted, and an empty box
void keep_blank(Slot& sl, uint32_t draws) {
    uint32_t* r = (uint32_t*)sl.keep_results.map;
    for (uint32_t k = 0; k < draws && k < rt_policy::kKeepDraws; k++, r += rt_policy::kKeepResultWords) {
        std::memset(r, 0, rt_policy::kKeepResultWords * 4);
        r[4] = r[5] = r[6] = 0xFFFFFFFFu;
    }
    flush_mapped(sl.keep_results.memory, (uint64_t)std::min(draws, rt_policy::kKeepDraws) * rt_policy::kKeepResultWords * 4);
}

/// The slot's last frame's results, read when its next frame begins (three frames on, as the bounce's counts are): each
/// compared draw's piece held still or moved, and the frame's triangles are counted by that for the log. A piece that
/// moved is written again by its next draw, so one that moved once and stopped holds still again
void keep_read(State& s, Slot& sl) {
    const uint32_t n = sl.keep_n;
    if (sl.keep_ran && n && sl.keep_generation == s.keep_generation) {
        invalidate_mapped(sl.keep_results.memory, (uint64_t)n * rt_policy::kKeepResultWords * 4);
        const uint32_t* r = (const uint32_t*)sl.keep_results.map;
        KeepCount& c = s.keep_count;
        uint64_t all = 0, still = 0, fresh = 0;
        for (uint32_t k = 0; k < n; k++, r += rt_policy::kKeepResultWords) {
            const uint32_t triangles = sl.keep_size[k], what = sl.keep_what[k] & 0xffu;
            const bool again = (sl.keep_what[k] & kKeepAgain) != 0;
            all += triangles;
            if (again) c.again += triangles;
            Piece* p = sl.keep_piece[k] < s.pieces.size() ? &s.pieces[sl.keep_piece[k]] : nullptr;
            if (p && r[3]) {
                for (int a = 0; a < 3; a++) p->lo[a] = rt_policy::from_ordered_bits(r[4 + a]), p->hi[a] = rt_policy::from_ordered_bits(r[7 + a]);
                p->has_box = true;
            }
            if (!p || what == rt_policy::kKeepCount) {
                c.unfollowed += triangles;
            } else if (what == rt_policy::kKeepWrite) {
                if (sl.keep_what[k] & kKeepRewrite) {
                    c.moved += triangles;
                    if (again) c.again_moved += triangles;
                } else {
                    fresh += triangles, c.pieces_fresh++;
                }
            } else {
                float off, in_tolerances;
                std::memcpy(&off, &r[0], 4), std::memcpy(&in_tolerances, &r[10], 4);
                c.holes += r[2];
                c.band[rt_policy::keep_band(off)] += triangles;
                if (in_tolerances <= 1.0f) {
                    c.within += triangles;
                    if (p->still < 0xFFFFFFFFu) p->still++;
                    (p->still >= rt_policy::kKeepStill ? still : c.settling) += triangles;
                } else {
                    c.over += triangles, c.moved += triangles;
                    if (again) c.again_moved += triangles;
                    p->still = 0, p->written = false;
                }
            }
        }
        c.frames++, c.draws += n, c.all += all, c.still += still, c.fresh += fresh;
        c.fresh_most = std::max(c.fresh_most, fresh), c.build_most = std::max(c.build_most, all - still);
        c.fresh_over[0] += fresh > 5000, c.fresh_over[1] += fresh > 20000, c.fresh_over[2] += fresh > 50000;
    }
    if (n) keep_blank(sl, n);
    sl.keep_n = sl.keep_triangles = 0, sl.keep_ran = false;
}

/// A part of the pool for that many triangles: one a dropped piece of as many left, else after the last given out
bool keep_take(State& s, uint32_t triangles, uint32_t& first) {
    if (auto it = s.keep_free.find(triangles); it != s.keep_free.end() && !it->second.empty()) {
        first = it->second.back(), it->second.pop_back();
        return true;
    }
    if (triangles > s.keep_room - s.pool_used) return false;
    first = s.pool_used, s.pool_used += triangles;
    return true;
}

/// The pieces the game no longer draws, looked through: one of a thing that is drawn all the same, by its own block, is
/// another level of detail's leftover, and one in view that is not drawn is hidden (the game draws nothing it finds
/// covered) or gone: both are dropped. One out of view stays, which is what keeping is for, until the pool is nine
/// tenths full: then the ones not drawn for longest go
void keep_drop(State& s, uint64_t now) {
    KeepCount& c = s.keep_count;
    const auto drop = [&](Piece& p) {
        p.gone = true;
        s.piece_of.erase(p.key), s.keep_dropped.insert(p.key);
        s.keep_free[p.triangles].push_back(p.first);
        s.keep_live -= p.triangles;
    };
    std::vector<std::pair<uint64_t, uint32_t>> kept;   // (the ones out of view: when last drawn, and which)
    for (uint32_t k = 0; k < s.pieces.size(); k++) {
        Piece& p = s.pieces[k];
        if (p.gone || now - p.seen <= rt_policy::kKeepUnseen) continue;
        if (!p.has_box) {   // (no triangle of it was ever counted)
            drop(p);
            continue;
        }
        // (the thing it is a piece of is drawn, by its own block, and this piece is not: another level of detail's leftover)
        bool replaced = false;
        if (auto it = s.keep_blocks.find(p.placed); p.placed && it != s.keep_blocks.end())
            replaced = now - it->second <= 2 * rt_policy::kKeepLook;
        const float middle[3] = {(p.lo[0] + p.hi[0]) * 0.5f, (p.lo[1] + p.hi[1]) * 0.5f, (p.lo[2] + p.hi[2]) * 0.5f};
        if (replaced) c.dropped_replaced += p.triangles, drop(p);
        else if (rt_policy::in_view(s.keep_vp, middle)) c.dropped_hidden += p.triangles, drop(p);
        else kept.emplace_back(p.seen, k);
    }
    if (s.keep_live > (uint64_t)s.keep_room / 10 * 9) {
        std::sort(kept.begin(), kept.end());
        for (size_t i = 0; i < kept.size() && s.keep_live > (uint64_t)s.keep_room / 10 * 8; i++)
            c.dropped_room += s.pieces[kept[i].second].triangles, drop(s.pieces[kept[i].second]);
    }
}

/// A captured draw as a piece: the one its key names (what it draws, and which draw of that it is in the frame), or a new
/// one with a part of the pool while there is room; its entry in the frame's table asks the pass to write its triangles
/// there (a new piece, or one that moved) or to compare them with what is there
void keep_note(State& s, Slot& sl, const VertexDraw& v, const Capture& where, uint64_t now) {
    if (!s.keep_made) return;
    if (sl.keep_n >= rt_policy::kKeepDraws) {
        s.keep_past_table++;
        return;
    }
    KeepThing& thing = s.keep_things[v.identity];
    if (thing.frame != now) {   // (the identity's first draw of the frame: what its last frame's draws came to)
        thing.dry = thing.frame != ~0ull && thing.count && !thing.hits ? thing.dry + 1 : 0;
        if (thing.dry >= rt_policy::kKeepDry) thing.moves = true;
        thing.frame = now, thing.count = thing.hits = 0;
    }
    thing.count++;
    const bool by_order = thing.moves || !v.placed;
    const uint64_t who = by_order ? v.identity : rt_policy::keep_mix(v.identity, v.placed);
    const uint32_t nth = s.keep_nth[who]++;
    const uint64_t key = rt_policy::piece_key(who, nth);
    if (by_order) s.keep_count.by_order += v.most_triangles;
    if (v.placed) s.keep_blocks[v.placed] = now;
    uint32_t index = 0xFFFFFFFFu, what = rt_policy::kKeepCount, at = 0;
    if (auto it = s.piece_of.find(key); it != s.piece_of.end()) {
        thing.hits++;
        if (s.pieces[it->second].triangles == v.most_triangles) index = it->second;
    } else if (uint32_t first = 0; keep_take(s, v.most_triangles, first)) {
        index = (uint32_t)s.pieces.size();
        Piece p;
        p.first = first, p.triangles = v.most_triangles, p.born = now, p.vertices = v.vertices, p.key = key;
        p.placed = by_order ? 0 : v.placed;
        s.keep_live += v.most_triangles;
        if (s.keep_dropped.erase(key)) s.keep_count.returned += v.most_triangles;
        s.pieces.push_back(p), s.piece_of.emplace(key, index);
    }
    if (index != 0xFFFFFFFFu) {
        Piece& p = s.pieces[index];
        what = p.written ? rt_policy::kKeepCompare : rt_policy::kKeepWrite;
        if (!p.written && p.born != now) what |= kKeepRewrite;
        p.seen = now, at = p.first;
    }
    uint32_t* e = (uint32_t*)sl.keep_table.map + (size_t)sl.keep_n * rt_policy::kKeepEntryWords;
    e[0] = sl.keep_triangles, e[1] = (uint32_t)(where.offset / (3 * rt_policy::kCaptureBytes)), e[2] = at, e[3] = what & 0xffu;
    sl.keep_piece[sl.keep_n] = index, sl.keep_what[sl.keep_n] = what | (nth ? kKeepAgain : 0u), sl.keep_size[sl.keep_n] = v.most_triangles;
    sl.keep_n++, sl.keep_triangles += v.most_triangles;
}

/// The frame's captured draws compared with their pieces' kept triangles, or written there (shaders/rt_keep.comp), after
/// the capture was unprojected for the structure: the capture is read, not changed
void keep_pass(State& s, Slot& sl, VkCommandBuffer cmd, const Camera& cam, uint64_t now) {
    if (!s.keep_made || !sl.keep_n || !sl.keep_triangles) return;
    GprofSpan gp(cmd, "rtao: the kept world measured");
    uint32_t* e = (uint32_t*)sl.keep_table.map + (size_t)sl.keep_n * rt_policy::kKeepEntryWords;
    e[0] = sl.keep_triangles, e[1] = e[2] = 0, e[3] = rt_policy::kKeepCount;   // (the entry after the last: where its triangles end)
    flush_mapped(sl.keep_table.memory, (uint64_t)(sl.keep_n + 1) * rt_policy::kKeepEntryWords * 4);
    KeepPush kp{};
    kp.captured = s.capture.address, kp.pool = s.pool.address, kp.table = sl.keep_table.address, kp.results = sl.keep_results.address;
    kp.draws = sl.keep_n, kp.triangles = sl.keep_triangles, kp.flags = sl.depth_halved ? 1u : 0u;
    // (placed as the structure's triangles are: occlusion_pass)
    if (cam.is_exact) std::memcpy(kp.inv_vp, cam.exact, sizeof kp.inv_vp), kp.flags |= 2u;
    else rt_policy::column_major(cam.inv_vp, kp.inv_vp);
    if (!s.keep_told) {
        s.keep_told = true;
        logf("vk: rt keep: the capture is unprojected %s", cam.is_exact ? "from x, y and w (rt_policy.h exact_unprojection)"
                                                                     : "through the whole inverse");
    }
    std::memcpy(kp.eye, cam.eye, sizeof kp.eye), kp.reach = cam.reach;
    std::memcpy(s.keep_vp, cam.vp, sizeof s.keep_vp);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.keep_pipe);
    vkCmdPushConstants(cmd, s.extract_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof kp, &kp);
    vkCmdDispatch(cmd, (sl.keep_triangles + rt_policy::kTrianglesPerGroup - 1) / rt_policy::kTrianglesPerGroup, 1, 1);
    full_barrier(cmd, "rtao: the kept world measured");
    for (uint32_t k = 0; k < sl.keep_n; k++)
        if ((sl.keep_what[k] & 0xffu) == rt_policy::kKeepWrite && sl.keep_piece[k] < s.pieces.size()) s.pieces[sl.keep_piece[k]].written = true;
    sl.keep_ran = true, sl.keep_generation = s.keep_generation;
    s.keep_pass_frame = now;
}

/// What was counted since the last such lines, a frame's share of it, and the pool as it is now
void keep_log(State& s, const Camera& cam, uint64_t now) {
    KeepCount& c = s.keep_count;
    if (!c.frames) return;
    // the pieces no longer drawn: out of view, hidden (the game draws nothing it finds covered), or another piece drawn in
    // their place (another level of detail: of the same vertex buffer, where this one was)
    size_t unseen = 0;
    uint64_t unseen_triangles = 0, unseen_in_view = 0, unseen_replaced = 0, unseen_replaced_in_view = 0;
    std::unordered_map<uint64_t, std::vector<uint32_t>> drawn;
    for (uint32_t i = 0; i < s.pieces.size(); i++)
        if (!s.pieces[i].gone && now - s.pieces[i].seen <= rt_policy::kKeepUnseen && s.pieces[i].has_box) drawn[s.pieces[i].vertices].push_back(i);
    for (const Piece& p : s.pieces) {
        if (p.gone || now - p.seen <= rt_policy::kKeepUnseen) continue;
        unseen++, unseen_triangles += p.triangles;
        if (!p.has_box) continue;
        const float middle[3] = {(p.lo[0] + p.hi[0]) * 0.5f, (p.lo[1] + p.hi[1]) * 0.5f, (p.lo[2] + p.hi[2]) * 0.5f};
        const bool in_view = rt_policy::in_view(cam.vp, middle);
        if (in_view) unseen_in_view += p.triangles;
        bool replaced = false;
        if (auto it = drawn.find(p.vertices); it != drawn.end())
            for (uint32_t i : it->second) {
                const Piece& q = s.pieces[i];
                bool meets = true;
                for (int a = 0; a < 3; a++) meets = meets && q.lo[a] <= p.hi[a] && p.lo[a] <= q.hi[a];
                if (meets) {
                    replaced = true;
                    break;
                }
            }
        if (replaced) unseen_replaced += p.triangles;
        if (replaced && in_view) unseen_replaced_in_view += p.triangles;
    }
    const double f = (double)c.frames;
    logf("vk: rt keep: frame %llu, measured over %llu frames: a frame's %.0f captured draws hold %.0f triangles; %.0f of them (%.1f%%) "
         "are of pieces that held still for %u frames or more, %.0f of pieces holding still for fewer, %.0f of pieces that moved, %.0f of "
         "pieces new that frame (%.2f pieces a frame; the most in one frame %llu triangles), %.0f not followed (no room in the pool); "
         "a frame would build over %.0f triangles, %llu at most",
         (unsigned long long)now, (unsigned long long)c.frames, c.draws / f, c.all / f, c.still / f, c.all ? 100.0 * c.still / c.all : 0.0,
         rt_policy::kKeepStill, c.settling / f, c.moved / f, c.fresh / f, c.pieces_fresh / f, (unsigned long long)c.fresh_most,
         c.unfollowed / f, (c.all - c.still) / f, (unsigned long long)c.build_most);
    logf("vk: rt keep: how far a compared piece's farthest corner was from its kept place, in triangles a frame: up to 0.001 unit "
         "%.0f, 0.01: %.0f, 0.1: %.0f, 1: %.0f, more: %.0f; within the tolerance (%g and %g a unit from the eye) %.0f, over it %.0f; "
         "%.1f triangles a frame were one in the capture or in the pool and not in the other; draws that are not the frame's first of "
         "what they draw: %.0f triangles a frame, %.0f of them moved; the pool holds %zu pieces, %u of %u triangles; %zu pieces (%llu "
         "triangles) were not drawn for %llu frames, %llu triangles of them with their box's middle in view, %llu with a piece of the "
         "same vertex buffer drawn where they were (%llu of those in view); %llu draws past the table",
         c.band[0] / f, c.band[1] / f, c.band[2] / f, c.band[3] / f, c.band[4] / f, (double)rt_policy::kKeepTolerance,
         (double)rt_policy::kKeepToleranceFar, c.within / f, c.over / f, c.holes / f, c.again / f, c.again_moved / f, s.pieces.size(),
         s.pool_used, s.keep_room, unseen, (unsigned long long)unseen_triangles, (unsigned long long)rt_policy::kKeepUnseen,
         (unsigned long long)unseen_in_view, (unsigned long long)unseen_replaced, (unsigned long long)unseen_replaced_in_view,
         (unsigned long long)s.keep_past_table);
    logf("vk: rt keep: frames whose new pieces hold over 5,000 triangles: %llu, over 20,000: %llu, over 50,000: %llu",
         (unsigned long long)c.fresh_over[0], (unsigned long long)c.fresh_over[1], (unsigned long long)c.fresh_over[2]);
    logf("vk: rt keep: dropped, in triangles a frame: %.0f of pieces with another of their vertex buffer drawn where they were, "
         "%.0f of pieces in view and not drawn, %.0f for room; %.0f a frame are of pieces drawn again after they were dropped; the "
         "pieces that are not dropped hold %llu triangles; %.0f triangles a frame are of draws known by their order among their "
         "identity's (their own block is another each frame, or they have none)",
         c.dropped_replaced / f, c.dropped_hidden / f, c.dropped_room / f, c.returned / f, (unsigned long long)s.keep_live, c.by_order / f);
    c = {};
}

/// The slot's frame begins, outside a pass: the frame before's scene is this frame's, the slot's last counts are kept for the
/// log, and its triangle count, the capture's byte count and its vertices are cleared (NaN vertices: inactive triangles)
void begin_frame(State& s, Slot& sl, VkCommandBuffer cmd, uint64_t now) {
    if (s.keep_made) {   // (the kept world, measured: the slot's last frame's counts, and no draw of this frame's yet)
        if (s.keep_pass_frame != ~0ull && now - s.keep_pass_frame > rt_policy::kKeepGap) {
            logf("vk: rt keep: the pass was away for %llu frames (a load): its %zu pieces forgotten",
                 (unsigned long long)(now - s.keep_pass_frame), s.pieces.size());
            s.pieces.clear(), s.piece_of.clear(), s.pool_used = 0, s.keep_generation++, s.keep_pass_frame = ~0ull;
            s.keep_free.clear(), s.keep_dropped.clear(), s.keep_live = 0, s.keep_things.clear(), s.keep_blocks.clear();
        }
        keep_read(s, sl);
        if (now % rt_policy::kKeepLook == 0 && s.keep_pass_frame != ~0ull) keep_drop(s, now);
        s.keep_nth.clear();
    }
    // (the bounce's count of the slot's last frame, three frames ago: what the lit scene's sunlit and shaded pixels looked like)
    if (sl.trust_frame != ~0ull && sl.trust.map) {
        invalidate_mapped(sl.trust.memory, 64);
        std::memcpy(s.looks_counts, sl.trust.map, sizeof s.looks_counts);
        rt_policy::looks_blend(s.looks, s.looks_counts);
        sl.trust_frame = ~0ull;
    }
    const Slot* last = nullptr;
    for (const Slot& o : s.slots)
        if (o.frame != ~0ull && o.frame < now && (!last || o.frame > last->frame)) last = &o;
    const Slot::Target* before = last ? scene_of(*last) : nullptr;
    s.has_scene = before != nullptr;
    if (before) s.scene = *before;
    if (sl.frame != ~0ull) {
        s.last_draws = sl.draws, s.last_late = sl.late, s.last_mesh_cutouts = sl.mesh_cutouts;
        s.last_lit = sl.lit_draws, s.last_lit_indices = sl.lit_indices;
        s.last_captured = sl.captured, s.last_captured_indices = sl.captured_indices;
        if (!sl.reuse) {   // (a frame that traced an earlier frame's structure captured nothing: its counts say nothing)
            s.last_would_side = sl.would_side, s.last_would_all = sl.would_all, s.last_side_used = sl.side_used, s.last_side_draws = sl.side_draws;
            // (whether the casters known are the scene's, kept steady from frame to frame: rt_policy.h casters_trusted)
            s.trusted = rt_policy::casters_trusted(s.last_would_side, s.last_would_all, s.trusted && now - sl.frame < rt_policy::kCastersGap);
        }
        std::memcpy(s.last_left, sl.left, sizeof sl.left);
    }
    sl.reuse = rt_policy::structure_reused(s.shape.every, s.structure_frame, now);
    if (sl.reuse) {   // (nothing of the slot's is written this frame: its counts alone begin again)
        sl.frame = now, sl.draws = 0, sl.late = 0, sl.mesh_cutouts = 0, sl.built = false, sl.n_cameras = 0, sl.n_targets = 0;
        sl.lit_draws = sl.lit_indices = 0;
        sl.captured = sl.captured_indices = 0, sl.n_same = sl.n_other = 0;
        sl.side_draws = sl.would_side = sl.would_all = 0;
        std::memset(sl.left, 0, sizeof sl.left);
        return;
    }
    // (the mesh draws' triangles of the slot's last frame, as the GPU counted them: copied at its break, three frames ago)
    invalidate_mapped(sl.peek.memory, 16);
    std::memcpy(&sl.mesh_seen, sl.peek.map, 4);
    // (the vertices that frame may have written: what it was built over, and what its draws came to if that was more)
    if (sl.dirty != 0xFFFFFFFFu && sl.mesh_seen != 0xFFFFFFFFu)
        sl.dirty = (uint32_t)std::min<uint64_t>(s.set.triangles, std::max<uint64_t>(sl.dirty, (uint64_t)sl.capture_used + sl.mesh_seen));
    const uint64_t clear = sl.dirty == 0xFFFFFFFFu ? sl.vertices.bytes : std::min<uint64_t>(sl.vertices.bytes, (uint64_t)sl.dirty * 36);
    sl.frame = now, sl.draws = 0, sl.late = 0, sl.mesh_cutouts = 0, sl.built = false, sl.n_cameras = 0, sl.n_targets = 0;
    sl.lit_draws = sl.lit_indices = 0;
    sl.captured = sl.captured_indices = sl.capture_used = 0, sl.n_same = sl.n_other = 0;
    sl.side_used = sl.side_draws = sl.would_side = sl.would_all = 0;
    sl.side_casters = rt_policy::casters_in_side(s.follow, s.trusted);   // (which part the frame's side holds)
    sl.dirty = 0xFFFFFFFFu;   // (until this frame's break says what it was built over)
    std::memset(sl.left, 0, sizeof sl.left);
    vkCmdFillBuffer(cmd, sl.counter.buffer, 0, 32, 0);
    if (clear) vkCmdFillBuffer(cmd, sl.vertices.buffer, 0, clear, 0x7fc00000u);
    // (and the side's vertices of its last frame, when the whole buffer was not cleared just now)
    if (sl.side_cleared && clear < sl.vertices.bytes)
        vkCmdFillBuffer(cmd, sl.vertices.buffer, (uint64_t)s.set.triangles * 36, (uint64_t)sl.side_cleared * 36, 0x7fc00000u);
    sl.side_cleared = 0;
    if (s.capture_made && s.capture_side_dirty) {
        const uint64_t side_at = (uint64_t)s.set.triangles * 3 * rt_policy::kCaptureBytes;
        if (s.capture_dirty < s.capture.bytes)   // (the whole capture is cleared below otherwise)
            vkCmdFillBuffer(cmd, s.capture.buffer, side_at, std::min<uint64_t>(s.capture_side_dirty, s.capture.bytes - side_at), 0x7fc00000u);
        s.capture_side_dirty = 0;
    }
    // (what the last frame's draws were given of the capture, NaN again: a draw that writes less than its part leaves the rest so)
    if (s.capture_made && s.capture_dirty)
        vkCmdFillBuffer(cmd, s.capture.buffer, 0, std::min<uint64_t>(s.capture_dirty, s.capture.bytes), 0x7fc00000u), s.capture_dirty = 0;
    full_barrier(cmd, "rtao: the slot's buffers cleared");
}

/// A draw's target counted among the frame's: the one with the most opaque draws is the next frame's scene
void count_target(Slot& sl, Texture* color, uint32_t level, uint32_t layer, Texture* depth, uint32_t depth_level, uint32_t depth_layer,
                  uint32_t width, uint32_t height) {
    int i = 0;
    while (i < sl.n_targets && sl.targets[i].color != color) i++;
    if (i == sl.n_targets && sl.n_targets < 4) {
        Slot::Target& t = sl.targets[sl.n_targets++];
        t.color = color, t.level = level, t.layer = layer, t.depth = depth, t.depth_level = depth_level;
        t.depth_layer = depth_layer, t.width = width, t.height = height, t.draws = 0;
    }
    if (i < sl.n_targets) sl.targets[i].draws++;
}

}   // namespace

void note_geometry(VkCommandBuffer cmd, const Geometry& g) {
    if (!rt_wanted()) return;
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.told_geometry) {   // (once: the first mesh draw offered, and why it may be refused)
        s.told_geometry = true;
        logf("vk: rtao: the first mesh draw's records offered: device %s, records %s, position lines %s", device_ready() ? "ready" : "not ready",
             g.records ? "given" : "none", rt_probe::has_position(g.position_lines) ? "known" : "unknown");
    }
    if (!device_ready() || !g.records || !rt_probe::has_position(g.position_lines)) return;
    if (!make_pipelines(s) || !slots_ready(s)) return;
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if (sl.frame != now) begin_frame(s, sl, cmd, now);
    const Camera* cam = camera_for(s, sl, g.width, g.height, g.cameras, g.n_cameras);
    if (!cam) return;
    count_target(sl, g.color, g.level, g.layer, g.depth, g.depth_level, g.depth_layer, g.width, g.height);
    if (sl.reuse) return;   // (the frame's scene and camera are known by it; its triangles are an earlier frame's)
    // (a cutout's cards are whole in its records: left out, rt_policy.h spirv_discards)
    if (g.cutout && !rt_policy::cutouts_kept_now(s.cutouts, s.cutouts_check, now)) {
        sl.mesh_cutouts++;
        return;
    }
    ExtractPush pc{};
    pc.records = g.records, pc.vertices = sl.vertices.address, pc.counter = sl.counter.address;
    pc.words = g.words, pc.lines = g.position_lines, pc.capacity = s.set.triangles;
    if (cam->is_exact) std::memcpy(pc.inv_vp, cam->exact, sizeof pc.inv_vp), pc.flags = 2u;
    else rt_policy::column_major(cam->inv_vp, pc.inv_vp);
    std::memcpy(pc.eye, cam->eye, sizeof pc.eye), pc.reach = cam->reach;
    const uint32_t most = g.groups ? g.groups * std::max(1u, g.vertices_per_group) / 3 : 4096;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.extract_pipe);
    vkCmdPushConstants(cmd, s.extract_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, &pc);
    vkCmdDispatch(cmd, rt_policy::extraction_groups(most), 1, 1);
    sl.draws++;
    if (sl.built) sl.late++;
    descriptors_disturbed();   // (another program's pipeline is bound now)
}

bool note_vertex_draw(VkCommandBuffer cmd, const VertexDraw& v, Capture& where) {
    if (!rt_wanted()) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!device_ready() || !make_pipelines(s) || !slots_ready(s)) return false;
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if (sl.frame != now) {
        end_pass(cmd);   // (the slot's buffers cannot be cleared in a pass)
        begin_frame(s, sl, cmd, now);
    }
    const bool scene = s.has_scene && v.color == s.scene.color && v.width == s.scene.width && v.height == s.scene.height;
    if (!v.prepass) {   // (the lit pass draws the prepass's triangles again: counted, so the log can say the prepass has them all)
        if (scene && v.opaque && v.depth_write) sl.lit_draws++, sl.lit_indices += v.indices;
        return false;
    }
    if (!v.depth_write) return false;
    // (the camera is the first one a depth-tested draw of the prepass names: the scene's targets are the prepass's, its depth
    // the one the rays start from)
    const Camera* cam = camera_of_size(sl, v.width, v.height);
    if (!cam && v.opaque) cam = camera_for(s, sl, v.width, v.height, v.cameras, v.n_cameras);
    if (v.opaque && cam) count_target(sl, v.color, v.level, v.layer, v.depth, v.depth_level, v.depth_layer, v.width, v.height);
    if (!s.capture_made || sl.reuse || !scene) return false;
    const auto left = [&](Left why) {
        sl.left[why]++;
        return false;
    };
    if (!v.opaque) return left(kLeftUntested);
    if (!v.triangles) return left(kLeftTopology);
    if (!v.captures) return left(kLeftProgram);
    if (v.cutout && !rt_policy::cutouts_kept_now(s.cutouts, s.cutouts_check, now)) return left(kLeftCutout);
    if (!cam || !same_camera(sl, *cam, v)) return left(kLeftCamera);
    if (sl.built) return left(kLeftLate);
    if (!v.most_triangles) return left(kLeftCount);
    if (s.scan.size > 0) {   // (RX_VK_RTAO_SCAN: this turn's group alone; each of its draws told once a turn)
        const uint32_t nth = sl.captured + sl.left[kLeftScan];
        if (!rt_policy::scan_keeps(s.scan, now, nth)) return left(kLeftScan);
        if (now % (uint64_t)s.scan.frames == 0)
            logf("vk: rtao: scan: frame %llu: vertex draw %u alone with its group in the structure (program %016llx, %u indices)",
                 (unsigned long long)now, nth, (unsigned long long)v.program, v.indices);
    }
    const uint64_t triangle = 3 * rt_policy::kCaptureBytes;
    // what the game draws into none of its shadow maps is no caster: into the part of the structure that is not opaque, where a
    // ray toward the sun or a lamp does not look (rt_policy.h shadow_map_target, casters_in_side: the side holds the smaller
    // of the two parts). Only with such rays asked for
    const bool caster = !v.vertices || s.casters.find(v.vertices) != s.casters.end();
    sl.would_all += v.most_triangles;
    if (!caster) sl.would_side += v.most_triangles;
    const uint32_t side_room = rt_policy::side_triangles(s.set.triangles);
    if (s.follow && (s.shadows || s.bounce.on || s.lamp_set.on) && rt_policy::goes_to_side(caster, sl.side_casters) &&
        v.most_triangles <= side_room - sl.side_used) {
        where.offset = ((uint64_t)s.set.triangles + sl.side_used) * triangle, where.bytes = v.most_triangles * triangle;
        sl.side_used += v.most_triangles, sl.side_draws++;
        s.capture_side_dirty = std::max<uint64_t>(s.capture_side_dirty, (uint64_t)sl.side_used * triangle);
        sl.captured++, sl.captured_indices += v.indices;
        sl.depth_halved = v.depth_halved;
        keep_note(s, sl, v, where, now);
        return true;
    }
    if (v.most_triangles > s.set.triangles - sl.capture_used) return left(kLeftFull);
    where.offset = sl.capture_used * triangle, where.bytes = v.most_triangles * triangle;
    sl.capture_used += v.most_triangles;
    s.capture_dirty = std::max(s.capture_dirty, where.offset + where.bytes);
    sl.captured++, sl.captured_indices += v.indices;
    sl.depth_halved = v.depth_halved;
    keep_note(s, sl, v, where, now);
    return true;
}

void capture_begin(VkCommandBuffer cmd, const Capture& where) {
    State& s = st();
    const VkDeviceSize offset = where.offset, size = where.bytes;
    direct();
    vkCmdBindTransformFeedbackBuffersEXT(cmd, 0, 1, &s.capture.buffer, &offset, &size);
    vkCmdBeginTransformFeedbackEXT(cmd, 0, 0, nullptr, nullptr);   // (from the start of the draw's part: no counter to wait for)
}

void capture_end(VkCommandBuffer cmd) {
    direct();   // (the draw call first)
    vkCmdEndTransformFeedbackEXT(cmd, 0, 0, nullptr, nullptr);
}

Texture* scene_target() {
    if (!rt_wanted()) return nullptr;
    State& s = st();
    std::lock_guard lk(s.mu);
    const Slot& sl = s.slots[rt_policy::slot(texture_frame_no())];
    if (sl.frame != texture_frame_no()) return nullptr;
    const Slot::Target* t = scene_now(s, sl);
    return t ? t->color : nullptr;
}

namespace {

/// An image the game's occlusion can be written into: the R8 storage image its own programs write
bool game_ao_image(const Texture* t) {
    return t && t->image && t->format == VK_FORMAT_R8_UNORM && (t->usage & VK_IMAGE_USAGE_STORAGE_BIT);
}

/// The game's occlusion image written from an occlusion picture of ours, as the slot's uniform block says (rt_ao_game.comp)
bool write_game_ao(State& s, Slot& sl, VkCommandBuffer cmd, Texture* game_ao, const Image& from) {
    const VkImageView gv = view_of(s, s.game_views, game_ao, VK_FORMAT_R8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 0, 0);
    if (!gv || !from.view || !s.game_pipe) return false;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)};
    const VkDescriptorImageInfo from_info{s.point, from.view, VK_IMAGE_LAYOUT_GENERAL}, game_info{VK_NULL_HANDLE, gv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[3]{};
    for (uint32_t i = 0; i < 3; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &from_info;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[2].pImageInfo = &game_info;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.game_pipe);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.game_layout, 0, 3, w);
    vkCmdDispatch(cmd, (game_ao->width + 7) / 8, (game_ao->height + 7) / 8, 1);
    full_barrier(cmd, "rtao: the game's occlusion image written");
    return true;
}

/// The game's occlusion image written as unoccluded: its own programs were left out this frame and the rays could not be
/// traced, so the lighting is not to read a frame's leftovers
void blank_game_ao(State& s, VkCommandBuffer cmd, Texture* game_ao) {
    Slot& sl = s.slots[rt_policy::slot(texture_frame_no())];
    if (!game_ao_image(game_ao) || !s.slots_made || !sl.params.map) return;
    AoParams pr{};
    pr.flags = 64, pr.ao_size[0] = pr.ao_size[1] = 1, pr.strength = 1.0f;
    std::memcpy(sl.params.map, &pr, sizeof pr);
    flush_mapped(sl.params.memory, sizeof pr);
    if (write_game_ao(s, sl, cmd, game_ao, s.history[s.latest]) && !s.told_blank) {
        s.told_blank = true;
        logf("vk: rtao: a frame's occlusion could not be traced after the game's own was left out: its image written as unoccluded "
             "for that frame (frame %llu), and the game makes its own again until the rays are back",
             (unsigned long long)texture_frame_no());
    }
}

/// The lamps' visibility at each pixel (shaders/rt_lamp.comp), once the frame's structure is there: a ray toward each of the
/// lamps near it, of the game's list as the frame read it (note_lights). Nothing without the switch, the list or a lamp near
void lamp_pass(State& s, Slot& sl, VkCommandBuffer cmd, const Slot& structures, const Camera& cam, VkImageView depth_view, uint32_t width,
               uint32_t height, uint64_t now) {
    if (!rt_policy::lamps_now(s.lamp_set, now) || s.lamps_frame != now || !s.lamp_pipe || !sl.lamps.map) return;
    if (!(cam.reach > 0.0f)) return;   // (the eye's place is not known: which lamps are near is not either)
    // (a lamp the list gains or drops as the view turns: kept while it is only out of view, gone over some frames if not)
    if (s.followed_frame != now) {
        rt_policy::lamps_follow(s.lamps, s.listed, s.followed_frame == ~0ull || now < s.followed_frame ? ~0ull : now - s.followed_frame, cam.vp,
                                cam.eye);
        s.followed_frame = now;
    }
    if (s.lamps.empty()) return;
    if (!s.lamp.view || s.lamp.width != width || s.lamp.height != height) return;
    struct {
        int32_t count[4];
        float lamp[rt_policy::kLampsMost][12];
    } block{};
    block.count[0] = (int32_t)rt_policy::nearest_lamps(s.lamps, cam.eye, block.lamp, rt_policy::kLampsMost);
    s.lamps_near = (uint32_t)block.count[0];
    if (!block.count[0]) return;
    std::memcpy(sl.lamps.map, &block, sizeof block);
    flush_mapped(sl.lamps.memory, sizeof block);
    GprofSpan gp(cmd, "rt lamps: the rays traced");
    VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as.accelerationStructureCount = 1, as.pAccelerationStructures = &structures.tlas;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)}, lamps{sl.lamps.buffer, 0, sizeof block};
    const VkDescriptorImageInfo depth_info{s.point, depth_view, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo lit_info{VK_NULL_HANDLE, s.lamp.view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[5]{};
    for (uint32_t i = 0; i < 5; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &depth_info;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[2].pNext = &as;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[3].pImageInfo = &lit_info;
    w[4].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[4].pBufferInfo = &lamps;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.lamp_pipe);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.lamp_layout, 0, 5, w);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    full_barrier(cmd, "rt lamps: the rays traced");
    s.lamp_frame = now;
    if (!s.told_lamps) {
        s.told_lamps = true;
        logf("vk: rt lamps: on: the game's list has %zu lamps this frame, %u of them near the eye; a ray toward each lamp near a pixel, "
             "a lamp's shadows reaching %g times its record's range (%g to %g units), a ray stopping %g short of its lamp, into channel "
             "%d of the game's shadow mask%s%s",
             s.lamps.size(), s.lamps_near, s.lamp_set.reach, rt_policy::kLampLeast, rt_policy::kLampFar, s.lamp_set.housing,
             s.lamp_set.channel,
             s.lamp_set.fairy ? "; the fairy's glow casts shadows too (RX_VK_RT_LAMPS_FAIRY=1)" : "",
             s.lamp_set.check ? " (RX_VK_RT_LAMPS_CHECK: off and on in turns)" : "");
    }
}

/// The lamps' shadows into the game's shadow mask, at its first read, before the game's blur of it: the darker of the
/// channel's own and the rays' (shaders/rt_shadow_mask.comp, as the sun's). False when the frame has none to write
bool lamp_write(State& s, Slot& sl, VkCommandBuffer cmd, uint64_t now) {
    if (s.lamp_frame != now || !s.lamp.view || !s.shadow_pipe || sl.frame != now) return false;
    const Slot::Target* scene = scene_now(s, sl);
    Texture* mask = s.mask;
    if (!scene || !scene->depth || !scene->depth->image || !mask || !mask->image || mask->format != VK_FORMAT_R8G8B8A8_UNORM ||
        !(mask->usage & VK_IMAGE_USAGE_STORAGE_BIT) || mask->width != scene->width || mask->height != scene->height)
        return false;
    const VkImageView dv = view_of(s, s.depth_views, scene->depth, scene->depth->format, VK_IMAGE_ASPECT_DEPTH_BIT, scene->depth_level,
                                   scene->depth_layer);
    const VkImageView mv = view_of(s, s.mask_views, mask, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, s.mask_level, s.mask_layer);
    if (!dv || !mv) return false;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)};
    const VkDescriptorImageInfo depth_info{s.point, dv, VK_IMAGE_LAYOUT_GENERAL}, rays_info{s.point, s.lamp.view, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo mask_info{VK_NULL_HANDLE, mv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[4]{};
    for (uint32_t i = 0; i < 4; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &depth_info;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[2].pImageInfo = &rays_info;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[3].pImageInfo = &mask_info;
    const int32_t push[2] = {s.lamp_set.channel, 0};
    full_barrier(cmd, "rt lamps: the game's shadow mask drawn");
    GprofSpan gp(cmd, "rt lamps: the shadows written");
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_pipe);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_layout, 0, 4, w);
    vkCmdPushConstants(cmd, s.shadow_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    vkCmdDispatch(cmd, (scene->width + 7) / 8, (scene->height + 7) / 8, 1);
    full_barrier(cmd, "rt lamps: the shadows written");
    return true;
}

/// The frame's occlusion into the game's image (occlusion_break, with the state held)
bool occlusion_pass(State& s, VkCommandBuffer cmd, Texture* game_ao) {
    if (!device_ready()) return fail("the device has no ray queries, or the extensions were not enabled");
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if (sl.built) return false;   // (once a frame)
    if (!game_ao_image(game_ao)) return fail("the game's occlusion image is not an R8 storage image");
    if (sl.frame != now || (!sl.reuse && !sl.draws && !sl.captured)) {
        if (!s.told_native && dev.mesh_shader && !s.capture_made) {
            s.told_native = true;
            logf("vk: rtao: no triangles this frame: the vertex draws' are not captured here (no transform feedback, or "
                 "RX_VK_RTAO_VERTEX=0), and the mesh draws run natively, which gives none (as compute they do: "
                 "RX_VK_MESH_SHADERS=compute)");
        }
        return fail("no triangles this frame");
    }
    const Slot::Target* scene = scene_now(s, sl);
    if (!scene || !scene->color || !scene->depth || !scene->depth->image) return fail("no scene target this frame");
    Texture* color = scene->color;
    Texture* depth = scene->depth;
    const uint32_t depth_level = scene->depth_level, depth_layer = scene->depth_layer;
    const uint32_t width = scene->width, height = scene->height;
    if (!(depth->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) return fail("the depth target cannot be sampled");
    if (!make_pipelines(s) || !slots_ready(s)) return fail("its pipelines were not made");
    const Camera* cam = camera_of_size(sl, width, height);
    if (!cam) return fail("no camera block for the scene's size this frame");
    const VkImageView dv = view_of(s, s.depth_views, depth, depth->format, VK_IMAGE_ASPECT_DEPTH_BIT, depth_level, depth_layer);
    if (!dv) return fail("no view of the scene's depth");
    if (!s.told_targets) {
        s.told_targets = true;
        logf("vk: rtao: the scene's targets: colour #%u, the prepass's depth #%u format %d usage %#x level %u layer %u (%u levels, %u "
             "layers), %ux%u; the game's occlusion image #%u %ux%u",
             color->id, depth->id, (int)depth->format, (unsigned)depth->usage, depth_level, depth_layer, depth->levels, depth->layers, width,
             height, game_ao->id, game_ao->width, game_ao->height);
    }
    sl.built = true;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    Slot& structures = sl.reuse ? s.slots[s.structure] : sl;   // (whose structures the rays trace)
    uint32_t mesh_seen = 0;
    bool timed = false;
    if (!sl.reuse) {
    // the mesh draws' triangle count, for the frames after (begin_frame reads it): before the vertex draws' are added
    full_barrier(cmd, "rtao: the frame's draws done");
    {
        const VkBufferCopy count{0, 0, 4};
        vkCmdCopyBuffer(cmd, sl.counter.buffer, sl.peek.buffer, 1, &count);
    }
    // the vertex draws' captured positions unprojected beside the mesh draws' triangles
    if (sl.captured) {
        full_barrier(cmd, "rtao: the vertex draws captured");
        GprofSpan gp(cmd, "rtao: the capture unprojected");
        CapturePush cp{};
        cp.captured = s.capture.address, cp.vertices = sl.vertices.address, cp.counter = sl.counter.address;
        cp.capacity = s.set.triangles, cp.triangles = sl.capture_used, cp.flags = sl.depth_halved ? 1u : 0u;
        // (from x, y and w where the camera is a perspective one: a far triangle is then where it was the frame before)
        if (cam->is_exact) std::memcpy(cp.inv_vp, cam->exact, sizeof cp.inv_vp), cp.flags |= 2u;
        else rt_policy::column_major(cam->inv_vp, cp.inv_vp);
        if (!s.told_exact) {
            s.told_exact = true;
            logf("vk: rtao: the captured triangles are placed in the world %s",
                 s.exact_check   ? "from their clip x, y and w and through the camera's whole inverse in turns (RX_VK_RTAO_EXACT_CHECK)"
                 : cam->is_exact ? "from their clip x, y and w (rt_policy.h exact_unprojection)"
                 : s.exact       ? "through the camera's whole inverse: it is not a perspective one"
                                 : "through the camera's whole inverse (RX_VK_RTAO_EXACT=0)");
        }
        std::memcpy(cp.eye, cam->eye, sizeof cp.eye), cp.reach = cam->reach;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.capture_pipe);
        vkCmdPushConstants(cmd, s.extract_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof cp, &cp);
        if (sl.capture_used) vkCmdDispatch(cmd, rt_policy::capture_groups(sl.capture_used), 1, 1);
        if (sl.side_used) {   // (the side's part of the capture into the side's vertices, counted beside the others)
            cp.captured = s.capture.address + (uint64_t)s.set.triangles * 3 * rt_policy::kCaptureBytes;
            cp.vertices = sl.vertices.address + (uint64_t)s.set.triangles * 36, cp.counter = sl.counter.address + 16;
            cp.capacity = rt_policy::side_triangles(s.set.triangles), cp.triangles = sl.side_used;
            vkCmdPushConstants(cmd, s.extract_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof cp, &cp);
            vkCmdDispatch(cmd, rt_policy::capture_groups(sl.side_used), 1, 1);
            sl.side_cleared = sl.side_used;
        }
        full_barrier(cmd, "rtao: the capture unprojected");   // (in the span: it ends when the dispatch has)
    }
    if (sl.captured) keep_pass(s, sl, cmd, *cam, now);   // (RX_VK_RT_KEEP=measure: the capture compared with the pieces' kept triangles)
    // the bottom level from the frame's triangles, then the top level over it
    full_barrier(cmd, "rtao: the triangles extracted");

    timed = gprof_on() && gprof_begin(cmd);   // (RX_VK_PASS_TIMING: the builds, then the rays)
    // (over the triangles the frame can hold, not the capacity: the mesh draws' count is the last frames')
    for (const Slot& o : s.slots) mesh_seen = std::max(mesh_seen, o.mesh_seen);   // (0xFFFFFFFF, none read yet, is the largest)
    sl.built_over = sl.dirty = rt_policy::build_triangles(s.set.triangles, sl.capture_used, mesh_seen);
    VkAccelerationStructureGeometryKHR bg[2] = {blas_geometry(sl, s.set.triangles), blas_side_geometry(sl, s.set.triangles)};
    // (the opaque part is the casters': the side, in a frame whose side holds them)
    if (sl.side_casters) bg[0].flags = 0, bg[1].flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    VkAccelerationStructureBuildGeometryInfoKHR bi{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bi.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bi.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    bi.dstAccelerationStructure = sl.blas;
    bi.geometryCount = 2, bi.pGeometries = bg;   // (the frame's draws but the side's and the mesh draws, then the side)
    bi.scratchData.deviceAddress = (sl.blas_scratch.address + 255) & ~255ull;
    direct();
    if (dev.accel_indirect && vkCmdBuildAccelerationStructuresIndirectKHR) {
        const VkDeviceAddress range = sl.counter.address;   // ({triangles, 0, 0, 0}, {the side's, 0, 0, 0}: two build ranges)
        const uint32_t stride = 16, most[2] = {s.set.triangles, rt_policy::side_triangles(s.set.triangles)};
        const uint32_t* pmost = most;
        vkCmdBuildAccelerationStructuresIndirectKHR(cmd, 1, &bi, &range, &stride, &pmost);
    } else {
        const VkAccelerationStructureBuildRangeInfoKHR r[2] = {{sl.built_over, 0, 0, 0}, {sl.side_used, 0, 0, 0}};
        const VkAccelerationStructureBuildRangeInfoKHR* pr = r;
        vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &pr);
    }
    // (a build is GPU work that vk_work.h does not count: without this the barrier after it is taken for one with nothing
    // before it and left out, and the top level, then the rays, read a structure still being built. The device was lost so)
    note_work();
    full_barrier(cmd, "rtao: the bottom level built");
    VkAccelerationStructureGeometryKHR tg = tlas_geometry(sl);
    VkAccelerationStructureBuildGeometryInfoKHR ti{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    ti.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    ti.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    ti.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    ti.dstAccelerationStructure = sl.tlas;
    ti.geometryCount = 1, ti.pGeometries = &tg;
    ti.scratchData.deviceAddress = (sl.tlas_scratch.address + 255) & ~255ull;
    VkAccelerationStructureBuildRangeInfoKHR tr{1, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* ptr = &tr;
    direct();
    vkCmdBuildAccelerationStructuresKHR(cmd, 1, &ti, &ptr);
    note_work();
    full_barrier(cmd, "rtao: the top level built");
    if (timed) gprof_end(cmd, "rtao: the structures built", 1, 0);
    s.structure = rt_policy::slot(now), s.structure_frame = now;
    }   // (!sl.reuse)
    timed = gprof_on() && gprof_begin(cmd);
    // the occlusion's own picture, the scene's size or half of it, and the last frames' of it
    const uint32_t ao_width = rt_policy::occlusion_size(width, s.shape.scale), ao_height = rt_policy::occlusion_size(height, s.shape.scale);
    // (the bounce's: half the scene's size unless asked, and the occlusion's at most)
    const int gi_scale = rt_policy::bounce_scale(s.bounce, s.shape.scale);
    const uint32_t gi_width = rt_policy::occlusion_size(width, gi_scale), gi_height = rt_policy::occlusion_size(height, gi_scale);
    bool fresh = false;
    if (!make_images(s, cmd, ao_width, ao_height, gi_width, gi_height, now, fresh)) return fail("the occlusion's images were not made");
    const bool history = rt_policy::history_usable(s.shape.denoise, !fresh, s.history_frame, now);
    AoParams pr{};
    rt_policy::column_major(cam->inv_vp, pr.inv_vp), rt_policy::column_major(s.history_vp, pr.prev_vp);
    pr.size[0] = (int32_t)width, pr.size[1] = (int32_t)height, pr.ao_size[0] = (int32_t)ao_width, pr.ao_size[1] = (int32_t)ao_height;
    pr.rays = s.shape.rays, pr.frame = (uint32_t)now;
    pr.radius = s.set.radius, pr.strength = s.set.strength, pr.bias = s.set.bias, pr.flags = s.set.debug;
    // (the casters known are not trusted to be the scene's: a ray toward the sun meets everything, as before the rule)
    if (structures.side_casters) pr.flags |= rt_policy::kSunMeetsAll;
    pr.scale = s.shape.scale, pr.history = history ? s.shape.history : 0;
    pr.gi_size[0] = (int32_t)gi_width, pr.gi_size[1] = (int32_t)gi_height, pr.gi_scale = gi_scale;
    // the sun, from the shadow maps drawn so far this frame (rt_policy.h more_sun)
    const bool lit_known = s.bounce.on && rt_policy::lighting_known(s.block_frame, now);
    if (s.shadows || s.bounce.on) {
        const State::Light* most = nullptr;
        if (s.lights_frame == now)
            for (int i = 0; i < s.n_lights; i++)
                if (!most || rt_policy::more_sun(s.lights[i].n_maps, s.lights[i].draws, most->n_maps, most->draws)) most = &s.lights[i];
        if (most) {
            for (int i = 0; i < 3; i++) s.sun[i] = -most->direction[i];   // (toward it: against the way its light goes)
            s.sun_frame = now;
            if (s.told_sun < 12 && (!s.told_sun || !rt_policy::same_light(s.sun, s.sun_told))) {   // (when it is another light's)
                s.told_sun++;
                std::memcpy(s.sun_told, s.sun, sizeof s.sun);
                logf("vk: rtao: the sun is toward (%.4f %.4f %.4f) in frame %llu, by %u shadow maps and %u draws into them (%d such "
                     "lights' maps drawn)",
                     s.sun[0], s.sun[1], s.sun[2], (unsigned long long)now, most->n_maps, most->draws, s.n_lights);
            }
        }
        if (rt_policy::sun_known(s.sun_frame, now)) {
            pr.sun[0] = s.sun[0], pr.sun[1] = s.sun[1], pr.sun[2] = s.sun[2], pr.sun[3] = s.sun_set.tangent;
            pr.shadow_rays = 1;
        } else if (lit_known && !s.shadows && (s.lighting.sun_way[0] != 0.0f || s.lighting.sun_way[1] != 0.0f || s.lighting.sun_way[2] != 0.0f)) {
            // (no shadow map says where the sun is: the lighting block does, for the bounce)
            for (int i = 0; i < 3; i++) pr.sun[i] = -s.lighting.sun_way[i];
            pr.sun[3] = s.sun_set.tangent, pr.shadow_rays = 1;
        }
    }
    pr.shadow_reach = s.sun_set.reach, pr.shadow_bias = s.sun_set.bias, pr.shadow_strength = s.sun_set.strength;
    pr.gi_side = s.set.triangles;   // (a triangle of the side is that many after its own number among the vertices)
    // the bounce light: a ray a pixel, and the last lit scene for what it meets, when that scene is the history's frame's
    if (s.bounce.on) {
        const bool past = rt_policy::bounce_past(!fresh, s.history_frame, now);
        if (!past) s.looks = {}, s.enclosed = 0.0f, s.enclosed_claims = 0;   // (a pause or another scene: what the last one's pixels looked like is not this one's)
        s.enclosed = rt_policy::enclosed_blend(s.enclosed, s.enclosed_claims, s.looks, pr.shadow_rays != 0);
        s.gain_now = rt_policy::bounce_turn(s.bounce.check, now) ? rt_policy::bounce_gain(s.bounce.gain, s.bounce.indoor, s.enclosed) : 0.0f;
        pr.gi_rays = 1, pr.gi_reach = s.bounce.reach, pr.gi_bias = s.sun_set.bias;
        pr.gi_most = rt_policy::bounce_cap(s.bounce.most, s.looks);
        pr.gi_gain = s.gain_now;
        pr.gi_history = past ? s.bounce.history : 0;
        pr.gi_seen = past && s.radiance_frame == s.history_frame ? 1 : 0;
        pr.gi_view = s.bounce.view;
        pr.gi_shade = s.looks.has_shade ? s.looks.shade : 0.0f;
        // (and in colour, for what a surface's own colour is taken against: rt_policy.h Bounce::tint)
        if (s.looks.has_shade) std::memcpy(pr.shade_look, s.looks.shade_colour, sizeof s.looks.shade_colour);
        pr.shade_look[3] = s.bounce.tint;
        pr.gi_reflects = s.bounce.reflects;
        pr.vertices[0] = (uint32_t)structures.vertices.address, pr.vertices[1] = (uint32_t)(structures.vertices.address >> 32);
        std::memcpy(pr.eye, cam->eye, sizeof cam->eye), pr.eye[3] = cam->reach > 0.0f ? 1.0f : 0.0f;
        // (a surface outside the picture that the rays have in the sun sends back what the picture's own such surfaces look like)
        if (s.looks.has_sunlit) std::memcpy(pr.sunlit, s.looks.sunlit, sizeof s.looks.sunlit), pr.sunlit[3] = pr.shadow_rays ? s.bounce.unseen : 0.0f;
    }
    std::memcpy(sl.params.map, &pr, sizeof pr);
    flush_mapped(sl.params.memory, sizeof pr);
    const Image& before = s.history[s.latest];
    const Image& after = s.history[s.latest ^ 1];
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof pr};
    const auto write = [&](VkWriteDescriptorSet& w, uint32_t binding, VkDescriptorType type, const VkDescriptorImageInfo* image) {
        w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = type;
        if (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) w.pBufferInfo = &params;
        else w.pImageInfo = image;
    };
    const VkDescriptorType ubo = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorType stored = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    const VkDescriptorImageInfo depth_info{s.point, dv, VK_IMAGE_LAYOUT_GENERAL};
    {   // the rays, blended with the last frames' occlusion
        VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        as.accelerationStructureCount = 1, as.pAccelerationStructures = &structures.tlas;
        const VkDescriptorImageInfo before_info{s.point, before.view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo after_info{VK_NULL_HANDLE, after.view, VK_IMAGE_LAYOUT_GENERAL};
        // (the bounce's three: without it the shader reads and writes none of them, and the occlusion's own stand there)
        const VkDescriptorImageInfo lit_info{s.point, s.bounce.on ? s.radiance.view : before.view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo gi_before_info{s.point, s.bounce.on ? s.gi[s.latest].view : before.view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo gi_after_info{VK_NULL_HANDLE, s.bounce.on ? s.gi[s.latest ^ 1].view : after.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[8]{};
        write(w[0], 0, ubo, nullptr), write(w[1], 1, sampled, &depth_info), write(w[2], 2, sampled, &before_info);
        write(w[3], 3, stored, &after_info);
        w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w[4].dstBinding = 4, w[4].descriptorCount = 1, w[4].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, w[4].pNext = &as;
        write(w[5], 5, sampled, &lit_info), write(w[6], 6, sampled, &gi_before_info), write(w[7], 7, stored, &gi_after_info);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.ao_pipe);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.ao_layout, 0, 8, w);
        vkCmdDispatch(cmd, (ao_width + 7) / 8, (ao_height + 7) / 8, 1);
        full_barrier(cmd, "rtao: the rays traced");
    }
    if (timed) gprof_end(cmd, "rtao: the rays traced", 1, 0);
    lamp_pass(s, sl, cmd, structures, *cam, dv, ao_width, ao_height, now);
    timed = gprof_on() && gprof_begin(cmd);
    const Image* result = &after;
    if (s.shape.denoise) {   // smoothed across, then down
        const Image* from = &after;
        for (int pass = 0; pass < 2; pass++) {
            const Image* to = &s.smooth[pass];
            const VkDescriptorImageInfo from_info{s.point, from->view, VK_IMAGE_LAYOUT_GENERAL};
            const VkDescriptorImageInfo to_info{VK_NULL_HANDLE, to->view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[3]{};
            write(w[0], 0, ubo, nullptr), write(w[1], 1, sampled, &from_info), write(w[2], 2, stored, &to_info);
            const int32_t step[2] = {pass == 0 ? 1 : 0, pass == 0 ? 0 : 1};
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.filter_pipe);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.filter_layout, 0, 3, w);
            vkCmdPushConstants(cmd, s.filter_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof step, step);
            vkCmdDispatch(cmd, (ao_width + 7) / 8, (ao_height + 7) / 8, 1);
            full_barrier(cmd, "rtao: the occlusion smoothed");
            from = to;
        }
        result = from;
    }
    // into the game's own occlusion image, which its lighting is about to read
    if (!write_game_ao(s, sl, cmd, game_ao, *result)) return fail("the game's occlusion image could not be written");
    if (timed) gprof_end(cmd, "rtao: the occlusion smoothed and written", 1, 0);
    s.shown_gi = nullptr;
    if (s.bounce.on) {   // the bounce smoothed: across and down, twice (what is blended with the next frames' is the unsmoothed one)
        timed = gprof_on() && gprof_begin(cmd);
        const Image* from = &s.gi[s.latest ^ 1];
        const VkDescriptorImageInfo picture_info{s.point, after.view, VK_IMAGE_LAYOUT_GENERAL};
        for (int pass = 0; pass < rt_policy::kBounceSmoothings; pass++) {
            const Image* to = &s.gi_smooth[pass & 1];
            const VkDescriptorImageInfo from_info{s.point, from->view, VK_IMAGE_LAYOUT_GENERAL};
            const VkDescriptorImageInfo to_info{VK_NULL_HANDLE, to->view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[4]{};
            write(w[0], 0, ubo, nullptr), write(w[1], 1, sampled, &picture_info), write(w[2], 2, sampled, &from_info);
            write(w[3], 3, stored, &to_info);
            int32_t step[2];
            rt_policy::bounce_step(pass, step);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.gi_filter_pipe);
            vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_layout, 0, 4, w);
            vkCmdPushConstants(cmd, s.shadow_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof step, step);
            vkCmdDispatch(cmd, (gi_width + 7) / 8, (gi_height + 7) / 8, 1);
            full_barrier(cmd, "rtgi: the bounce smoothed");
            from = to;
        }
        s.shown_gi = from;
        if (timed) gprof_end(cmd, "rtgi: the bounce smoothed", 1, 0);
        if (!s.told_bounce) {
            s.told_bounce = true;
            logf("vk: rtgi: on: a bounce ray for each pixel of a %ux%u picture (a pixel of it for %d of the scene's each way) within "
                 "%g units, blended over %d frames and smoothed, added to the lit scene "
                 "with gain %g, times %g in an enclosed place; a surface's light counts for %g times a sunlit one's look at most, one "
                 "outside the picture is given %g of it%s",
                 gi_width, gi_height, gi_scale, s.bounce.reach, s.bounce.history, s.bounce.gain, s.bounce.indoor, s.bounce.most, s.bounce.unseen,
                 s.bounce.view ? " (RX_VK_RTGI_VIEW: the bounce alone is shown)" : "");
        }
        if (s.frames % 600 == 0)
            logf("vk: rtgi: frame %llu: the last lit scene %s (kept in frame %llu, the history's is %llu), the sun %s; added to the "
                 "scene in %llu frames so far; in the lit scene a sunlit surface looks like %.4f %.4f %.4f for each unit it faces the sun "
                 "(%s; last count %u pixels), a shaded one like %.4f (%s; last count %u pixels; %u face the sun); the cap is %g; "
                 "the place is enclosed by %.2f (this view alone says %.2f), the gain %g",
                 (unsigned long long)now, pr.gi_seen ? "read" : "not there to read", (unsigned long long)s.radiance_frame,
                 (unsigned long long)s.history_frame, pr.shadow_rays ? "known" : "not known", (unsigned long long)s.bounce_frames,
                 s.looks.sunlit[0], s.looks.sunlit[1], s.looks.sunlit[2], s.looks.has_sunlit ? "counted" : "not counted yet", s.looks_counts[0],
                 s.looks.shade, s.looks.has_shade ? "counted" : "not counted yet", s.looks_counts[4], s.looks_counts[6], pr.gi_most,
                 s.enclosed, rt_policy::enclosed_of(s.looks, pr.shadow_rays != 0), s.gain_now);
    }
    // (this frame's occlusion is the next frame's history, found through this frame's camera)
    s.latest ^= 1, s.history_frame = now;
    std::memcpy(s.history_vp, cam->vp, sizeof s.history_vp);
    s.shown = result;
    s.frames++;
    if (s.frames % 600 == 1)
        logf("vk: rtao: frame %llu: pass %llu, the depth prepass's %u mesh draws and %u vertex draws (%u indices) in the structure, "
             "scene #%u, the occlusion into the game's image #%u (its own programs %s); an earlier frame: %u mesh draws, %u of them "
             "after its break, %u vertex draws captured (%u indices, ~%u triangles) against %u opaque vertex draws of its lit pass "
             "(%u indices); of the prepass's vertex draws left out: %u not depth tested, %u not triangles, %u of programs that do not "
             "capture, %u through another camera, %u after the break, %u of no known count (indirect), %u past the capacity; this "
             "frame's structure is %s over %u triangles (%u of the capture, the mesh draws' last seen as %u)",
             (unsigned long long)now, (unsigned long long)s.frames, sl.draws, sl.captured, sl.captured_indices, color->id, game_ao->id,
             s.chain_skipped ? "left out" : "run, and written over", s.last_draws, s.last_late, s.last_captured, s.last_captured_indices,
             s.last_captured_indices / 3, s.last_lit, s.last_lit_indices, s.last_left[kLeftUntested], s.last_left[kLeftTopology],
             s.last_left[kLeftProgram], s.last_left[kLeftCamera], s.last_left[kLeftLate], s.last_left[kLeftCount], s.last_left[kLeftFull],
             sl.reuse ? "an earlier frame's, built" : "built", structures.built_over, structures.capture_used, mesh_seen);

    if (s.frames % 600 == 1)
        logf("vk: rtao: left out of the structure as cutouts (their fragment stage can discard%s): %u of an earlier frame's vertex "
             "draws, %u of its mesh draws",
             s.cutouts ? "; RX_VK_RTAO_CUTOUTS keeps them, none left out" : "", s.last_left[kLeftCutout], s.last_mesh_cutouts);
    if (s.frames % 600 == 1 && (s.shadows || s.bounce.on || s.lamp_set.on))
        logf("vk: rtao: the game's shadow casters: %zu vertex buffers known from its shadow maps' draws; of an earlier frame's "
             "captured triangles %u of %u are of draws that are no caster's, %s (%u draws, %u triangles in the side)",
             s.casters.size(), s.last_would_side, s.last_would_all,
             !s.follow ? "which block the sun and the lamps all the same (RX_VK_RT_SHADOWS_CASTERS=0)"
             : s.trusted
                   ? "which the occlusion's and the bounce's rays meet and a ray toward the sun or a lamp does not"
                   : "too many for the list to be this place's: everything blocks the sun, and the casters alone a lamp; the side "
                     "holds the casters",
             s.last_side_draws, s.last_side_used);
    if (s.keep_made && s.frames % 600 == 1) keep_log(s, *cam, now);
    if (s.reason) logf("vk: rtao: on again (frame %llu)", (unsigned long long)now);
    s.reason = nullptr;
    if (!s.told) {
        s.told = true;
        if (s.shape.every > 1) logf("vk: rtao: the structure is built every %d frames (RX_VK_RTAO_BUILD_EVERY; 1: every frame)", s.shape.every);
        logf("vk: rtao: on, in place of the game's own occlusion: %ux%u, the occlusion %ux%u with %d rays a pixel within %g units, %s, "
             "strength %g, bias %g, up to %u triangles a frame within %g units of the eye (%s build), the vertex draws %s%s",
             width, height, ao_width, ao_height, s.shape.rays, s.set.radius,
             !s.shape.denoise ? "not denoised" : s.shape.history > 1 ? "blended over the last frames and smoothed" : "smoothed",
             s.set.strength, s.set.bias, s.set.triangles, cam->reach,
             dev.accel_indirect ? "indirect" : "capacity",
             s.capture_made ? "captured" : !s.vertex ? "left out (RX_VK_RTAO_VERTEX=0)" : "left out (no transform feedback)",
             s.set.debug ? " (RX_VK_RTAO_DEBUG)" : "");
    }
    return true;
}

}   // namespace

bool game_ao_dispatch(uint64_t program, const Texture* const* sampled, size_t n_sampled, Texture* written) {
    if (!rt_wanted() || !written) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    if (program == rt_policy::kGameAoProgram) {   // the first of them: the frame's chain begins with what it writes
        if (!game_ao_image(written)) return false;
        s.chain_frame = now, s.n_chain = 0, s.chain_skipped = false;
        s.chain_width = written->width, s.chain_height = written->height;
        if (!s.told_chain) {
            s.told_chain = true;
            logf("vk: rtao: the game's own occlusion found: program %016llx writes image #%u, %ux%u", (unsigned long long)program, written->id,
                 written->width, written->height);
        }
    } else {   // a blur after it: it reads an image of the chain and writes another of its kind
        if (s.chain_frame != now || !game_ao_image(written) || written->width != s.chain_width || written->height != s.chain_height) return false;
        bool reads = false;
        for (size_t i = 0; i < n_sampled; i++)
            for (int k = 0; k < s.n_chain; k++) reads |= sampled[i] == s.chain[k];
        if (!reads) return false;
    }
    bool known = false;
    for (int k = 0; k < s.n_chain; k++) known |= s.chain[k] == written;
    if (!known && s.n_chain < 8) s.chain[s.n_chain++] = written;
    // (left out once the ray-traced occlusion is being written into the image: until then the game's own fills it)
    const bool replaced = device_ready() && rt_policy::game_ao_replaced(s.game_ao_frame, now);
    s.chain_skipped = s.chain_skipped || replaced;
    return replaced;
}

Texture* game_ao_sampled(const Texture* const* sampled, size_t n_sampled) {
    if (!rt_wanted()) return nullptr;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    if (s.chain_frame != now || s.consumer_frame == now) return nullptr;
    for (size_t i = 0; i < n_sampled; i++)
        for (int k = 0; k < s.n_chain; k++)
            if (sampled[i] == s.chain[k]) return const_cast<Texture*>(s.chain[k]);
    return nullptr;
}

bool occlusion_break(VkCommandBuffer cmd, Texture* game_ao, Texture* mask, uint32_t mask_level, uint32_t mask_layer) {
    if (!rt_wanted() || !game_ao) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    if (s.consumer_frame == now) return false;   // (once a frame)
    s.consumer_frame = now;
    s.mask = mask, s.mask_level = mask_level, s.mask_layer = mask_layer, s.mask_frame = now, s.mask_done = false;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    const bool written = occlusion_pass(s, cmd, game_ao);
    if (written) s.game_ao_frame = now;
    else if (s.chain_skipped && s.chain_frame == now) blank_game_ao(s, cmd, game_ao);
    return written;
}

bool shadows_wanted() { return rt_wanted() && st().shadows; }
bool lamps_wanted() { return rt_wanted() && st().lamp_set.on; }
bool mask_wanted() { return rt_wanted() && (st().shadows || st().lamp_set.on); }

bool note_lights(uint64_t address, uint64_t bytes) {
    if (!rt_wanted() || !address) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.lamp_set.on) return false;
    const uint64_t now = texture_frame_no();
    if (s.lamps_frame == now) return true;
    uint32_t head[4];
    if (bytes < sizeof head || !memory_read_as_submitted(address, head, sizeof head)) return false;
    const uint32_t records = rt_policy::lamp_records(head, bytes);
    if (!records) return false;
    std::vector<uint32_t> words((size_t)records * rt_policy::kLampWords);
    if (!memory_read_as_submitted(address + rt_policy::kLampHeadBytes, words.data(), words.size() * 4)) return false;
    s.listed.clear();
    for (uint32_t r = 0; r < records; r++) {
        rt_policy::Lamp l;
        if (rt_policy::lamp_of(&words[(size_t)r * rt_policy::kLampWords], s.lamp_set, l)) s.listed.push_back(l);
    }
    s.lamps_frame = now;
    return true;
}
bool bounce_wanted() { return rt_wanted() && st().bounce.on; }
bool sun_wanted() { return rt_wanted() && (st().shadows || st().bounce.on || st().lamp_set.on); }

void note_lighting_block(const uint8_t* bytes, uint64_t n) {
    if (!rt_wanted()) return;
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.bounce.on) return;
    rt_policy::Lighting l;
    if (!rt_policy::lighting_block(bytes, n, l)) {
        if (!s.told_not_block) {
            s.told_not_block = true;
            logf("vk: rtgi: a lit draw's buffer of the lighting block's size is not the block (sun colour %g %g %g, its way %g %g %g, "
                 "ambient scale %g): the sun's colour is not known from it",
                 l.sun_colour[0], l.sun_colour[1], l.sun_colour[2], l.sun_way[0], l.sun_way[1], l.sun_way[2], l.ambient);
        }
        return;
    }
    s.block_frame = texture_frame_no(), s.lighting = l;
    if (!s.told_block) {
        s.told_block = true;
        logf("vk: rtgi: the lit draws' lighting block found (frame %llu): sun colour %.3f %.3f %.3f, its light goes %.3f %.3f %.3f, "
             "ambient scale %g",
             (unsigned long long)s.block_frame, l.sun_colour[0], l.sun_colour[1], l.sun_colour[2], l.sun_way[0], l.sun_way[1], l.sun_way[2],
             l.ambient);
    }
}

bool bounce_apply(VkCommandBuffer cmd) {
    if (!rt_wanted()) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if (!s.bounce.on || s.applied_frame == now) return false;
    // (the frame's rays were traced and its uniform block written: the occlusion's pass ran, and smoothed the bounce)
    if (s.game_ao_frame != now || !s.shown || !s.shown_gi || !s.apply_pipe || !s.radiance_pipe || sl.frame != now) return false;
    const Slot::Target* scene = scene_now(s, sl);
    if (!scene || !scene->color || !scene->depth || !scene->color->image || !scene->depth->image) return false;
    Texture* color = scene->color;
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT) ||
        !(color->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) {
        if (!s.told_scene) {
            s.told_scene = true;
            logf("vk: rtgi: the bounce is not added: the scene's colour #%u cannot be read and written here (format %d, usage %#x)", color->id,
                 (int)color->format, (unsigned)color->usage);
        }
        return false;
    }
    const VkImageView dv = view_of(s, s.depth_views, scene->depth, scene->depth->format, VK_IMAGE_ASPECT_DEPTH_BIT, scene->depth_level,
                                   scene->depth_layer);
    const VkImageView cv = view_of(s, s.scene_views, color, VK_FORMAT_R32_UINT, VK_IMAGE_ASPECT_COLOR_BIT, scene->level, scene->layer);
    if (!dv || !cv) return false;
    s.applied_frame = now;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)};
    const auto keep = [&] {   // the scene as it is now, at the rays' pictures' size: what the next frame's bounce rays read
        const VkDescriptorImageInfo scene_info{s.point, cv, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo kept_info{VK_NULL_HANDLE, s.radiance.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[3]{};
        for (uint32_t i = 0; i < 3; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &scene_info;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[2].pImageInfo = &kept_info;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.radiance_pipe);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.game_layout, 0, 3, w);
        vkCmdDispatch(cmd, (s.radiance.width + 7) / 8, (s.radiance.height + 7) / 8, 1);
        full_barrier(cmd, "rtgi: the lit scene kept");
    };
    // (the frame's count of what its sunlit and shaded pixels look like: begin_frame reads it three frames on)
    const bool counted = sl.trust.map != nullptr;
    if (counted) vkCmdFillBuffer(cmd, sl.trust.buffer, 0, 64, 0);
    full_barrier(cmd, "rtgi: the scene drawn");
    const bool timed = gprof_on() && gprof_begin(cmd);
    // (RX_VK_RTGI_VIEW shows the bounce in the scene's place: the scene is kept before that, not after)
    if (s.bounce.view) keep();
    {
        const VkDescriptorImageInfo depth_info{s.point, dv, VK_IMAGE_LAYOUT_GENERAL}, rays_info{s.point, s.shown->view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo bounce_info{s.point, s.shown_gi->view, VK_IMAGE_LAYOUT_GENERAL};
        const VkDescriptorImageInfo scene_info{VK_NULL_HANDLE, cv, VK_IMAGE_LAYOUT_GENERAL};
        // (the game's shadow mask, once this frame's is drawn and the rays' shadows are in it: whether a pixel is in the sun
        // by the game's own shadow maps, which have what is out of view; the rays' structure has only what the frame draws.
        // None: the rays' picture stands in at the binding and the pass is told so)
        Texture* mask = s.shadows && s.mask && s.mask_frame == now && s.mask_done ? s.mask : nullptr;
        if (mask && (!mask->image || mask->format != VK_FORMAT_R8G8B8A8_UNORM || !(mask->usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
                     mask->width != scene->width || mask->height != scene->height))
            mask = nullptr;
        const VkImageView mv = mask ? view_of(s, s.mask_views, mask, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, s.mask_level, s.mask_layer)
                                    : VK_NULL_HANDLE;
        const uint32_t sun_channel = mv ? (uint32_t)s.sun_set.channel + 1u : 0u;   // (0: no mask to read)
        const VkDescriptorImageInfo mask_info{s.point, mv ? mv : s.shown->view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w[6]{};
        for (uint32_t i = 0; i < 6; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
        w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
        w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &depth_info;
        w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[2].pImageInfo = &rays_info;
        w[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[3].pImageInfo = &bounce_info;
        w[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[4].pImageInfo = &scene_info;
        w[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[5].pImageInfo = &mask_info;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.apply_pipe);
        vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.apply_layout, 0, 6, w);
        const auto add = [&](float gain, bool count) {
            const struct {
                uint32_t counts[2];
                float gain;
                uint32_t sun_channel;   // the mask's channel that is the sun's shadow, plus 1 (0: no mask)
            } tp{{count ? (uint32_t)sl.trust.address : 0u, count ? (uint32_t)(sl.trust.address >> 32) : 0u}, gain, sun_channel};
            vkCmdPushConstants(cmd, s.apply_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof tp, &tp);
            vkCmdDispatch(cmd, (scene->width + 7) / 8, (scene->height + 7) / 8, 1);
            full_barrier(cmd, "rtgi: the bounce added");
        };
        // (the part of the gain the next frame's rays are to find in the scene first, with the count of the scene as the game
        // lit it; the scene kept; then the rest, which is not fed back: rt_policy.h kept_gain)
        const float kept = s.bounce.view ? s.gain_now : rt_policy::kept_gain(s.gain_now);
        add(kept, counted);
        if (counted) sl.trust_frame = now;
        if (!s.bounce.view) {
            keep();
            if (s.gain_now > kept) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.apply_pipe);   // (the kept scene's pass was bound since)
                vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.apply_layout, 0, 6, w);
                add(s.gain_now - kept, false);
            }
        }
    }
    if (timed) gprof_end(cmd, "rtgi: the bounce added and the scene kept", 1, 0);
    s.radiance_frame = now;   // (the frame the occlusion's history is of: its camera finds a place in both)
    s.bounce_frames++;
    return true;
}

void note_light_draw(const LightDraw& l) {
    if (!rt_wanted() || !l.depth) return;
    State& s = st();
    std::lock_guard lk(s.mu);
    if (!s.shadows && !s.bounce.on && !s.lamp_set.on) return;
    const uint64_t now = texture_frame_no();
    // what it draws the game lets cast a shadow (rt_policy.h shadow_map_target): known by its vertex buffer from now on
    if (l.vertices && rt_policy::shadow_map_target(l.width, l.height)) {
        if (s.casters.size() >= rt_policy::kCastersMost && s.casters.find(l.vertices) == s.casters.end()) {
            s.casters.clear();
            if (!s.casters_full)
                logf("vk: rtao: the game's shadow casters: the list was full (%zu vertex buffers) and starts again; what a place's "
                     "large shadow maps drew is not known again until the next load", rt_policy::kCastersMost);
            s.casters_full = true;
        }
        s.casters[l.vertices] = now;
    }
    if (s.lights_frame != now) s.lights_frame = now, s.n_lights = 0, s.n_light_buffers = 0;
    for (int i = 0; i < l.n_cameras && i < 8; i++) {
        if (!l.cameras[i]) continue;
        int at = 0;
        while (at < s.n_light_buffers && s.light_buffers[at] != l.cameras[i]) at++;
        if (at == s.n_light_buffers) {   // (a buffer not read yet this frame: is it a sun-like camera's block, and whose)
            if (s.n_light_buffers >= 16) return;
            s.light_buffers[at] = l.cameras[i], s.light_of[at] = -1, s.n_light_buffers++;
            float c[rt_probe::kCameraBytes / 4], direction[3];
            if (memory_read_as_submitted(l.cameras[i], c, sizeof c) && rt_policy::light_direction(c, direction)) {
                int k = 0;
                while (k < s.n_lights && !rt_policy::same_light(s.lights[k].direction, direction)) k++;
                if (k == s.n_lights && s.n_lights < 4) {
                    std::memcpy(s.lights[k].direction, direction, sizeof direction);
                    s.lights[k].draws = 0, s.lights[k].n_maps = 0, s.n_lights++;
                }
                if (k < s.n_lights) s.light_of[at] = (int8_t)k;
            }
        }
        if (s.light_of[at] >= 0) {
            State::Light& light = s.lights[s.light_of[at]];
            light.draws++;
            uint32_t m = 0;
            while (m < light.n_maps && (light.maps[m] != l.depth || light.layers[m] != l.layer)) m++;
            if (m == light.n_maps && light.n_maps < 8) light.maps[m] = l.depth, light.layers[m] = l.layer, light.n_maps++;
            return;
        }
    }
}

Texture* mask_sampled(const Texture* const* sampled, size_t n_sampled) {
    if (!rt_wanted()) return nullptr;
    State& s = st();
    std::lock_guard lk(s.mu);
    if ((!s.shadows && !s.lamp_set.on) || !s.mask || s.mask_frame != texture_frame_no() || s.mask_done) return nullptr;
    for (size_t i = 0; i < n_sampled; i++)
        if (sampled[i] == s.mask) return s.mask;
    return nullptr;
}

bool shadow_break(VkCommandBuffer cmd) {
    if (!rt_wanted()) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if ((!s.shadows && !s.lamp_set.on) || !s.mask || s.mask_frame != now || s.mask_done) return false;
    s.mask_done = true;
    // (the lamps' shadows first: the sun's pass below may have none to write this frame)
    const bool lamps_written = lamp_write(s, sl, cmd, now);
    if (!s.shadows) return lamps_written;
    // (RX_VK_RT_SHADOWS_CHECK: a channel written as all shadow, to see which one the lit passes take for the sun; 9: each for
    // 600 frames in turn; 11 to 14: the channel written as all lit instead, to see what the game itself had in it)
    const bool all_lit = s.shadow_check >= 11 && s.shadow_check <= 14;
    const int check = all_lit ? s.shadow_check - 10 : s.shadow_check == 9 ? (int)((now / 600) % 4) + 1 : s.shadow_check;
    const bool checked = check >= 1 && check <= 4;
    // (the frame's rays were traced and its uniform block written: the occlusion's pass ran)
    if (s.game_ao_frame != now || !s.shown || !s.shadow_pipe || sl.frame != now) return false;
    const Slot::Target* scene = scene_now(s, sl);
    if (!scene || !scene->depth || !scene->depth->image) return false;
    Texture* mask = s.mask;
    if (!mask->image || mask->format != VK_FORMAT_R8G8B8A8_UNORM || !(mask->usage & VK_IMAGE_USAGE_STORAGE_BIT) ||
        !(mask->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || mask->width != scene->width || mask->height != scene->height) {
        if (!s.told_mask) {
            s.told_mask = true;
            logf("vk: rtao: the sun's shadows are left to the game: its shadow mask #%u is not an RGBA8 storage image of the scene's size "
                 "(format %d, usage %#x, %ux%u)",
                 mask->id, (int)mask->format, (unsigned)mask->usage, mask->width, mask->height);
        }
        return false;
    }
    const VkImageView dv = view_of(s, s.depth_views, scene->depth, scene->depth->format, VK_IMAGE_ASPECT_DEPTH_BIT, scene->depth_level,
                                   scene->depth_layer);
    const VkImageView mv = view_of(s, s.mask_views, mask, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, s.mask_level, s.mask_layer);
    if (!dv || !mv) return false;
    // (no ray went toward the sun this frame, its direction not known: the mask is the game's)
    if (!checked && !rt_policy::sun_known(s.sun_frame, now)) return false;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)};
    const VkDescriptorImageInfo depth_info{s.point, dv, VK_IMAGE_LAYOUT_GENERAL}, rays_info{s.point, s.shown->view, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo mask_info{VK_NULL_HANDLE, mv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[4]{};
    for (uint32_t i = 0; i < 4; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &depth_info;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[2].pImageInfo = &rays_info;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[3].pImageInfo = &mask_info;
    // (the darker of the mask's and the rays', before the game's blur of the mask, which makes the edge)
    const int32_t push[2] = {checked ? check - 1 : s.sun_set.channel, checked ? (all_lit ? 2 : 1) : 0};
    full_barrier(cmd, "rtao: the game's shadow mask drawn");
    const bool timed = gprof_on() && gprof_begin(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_pipe);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.shadow_layout, 0, 4, w);
    vkCmdPushConstants(cmd, s.shadow_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    vkCmdDispatch(cmd, (scene->width + 7) / 8, (scene->height + 7) / 8, 1);
    full_barrier(cmd, "rtao: the sun's shadows written");
    if (timed) gprof_end(cmd, "rtao: the sun's shadows written", 1, 0);
    if (!s.told_mask) {
        s.told_mask = true;
        logf("vk: rtao: the sun's shadows on: rays within %g units toward a disc of %.2f degrees, strength %g, into the game's shadow "
             "mask #%u (format %d, usage %#x, %ux%u), channel %d%s",
             s.sun_set.reach, std::atan(s.sun_set.tangent) * 57.29578f, s.sun_set.strength, mask->id, (int)mask->format,
             (unsigned)mask->usage, mask->width, mask->height, push[0],
             checked ? (all_lit ? " (a check: written as all lit)" : " (a check: written as all shadow)") : "");
    }
    return true;
}

const Texture* blank_sampled(const Texture* const* sampled, size_t n_sampled) {
    static const rt_policy::Blank want = rt_policy::blank_from(getenv("RX_VK_RT_BLANK"));
    if (!want.format) return nullptr;
    for (size_t i = 0; i < n_sampled; i++) {
        const Texture* t = sampled[i];
        if (t && rt_policy::blank_is(want, (int)t->format, t->width, t->height, t->depth, t->layers)) return t;
    }
    return nullptr;
}

void blank(VkCommandBuffer cmd, Texture* t) {
    static const rt_policy::Blank want = rt_policy::blank_from(getenv("RX_VK_RT_BLANK"));
    static std::atomic<int> told{0};
    if (!t || !t->image) return;
    if (!(t->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        if (told++ < 4) logf("vk: rtao: RX_VK_RT_BLANK: texture #%u cannot be cleared (usage %#x)", t->id, (unsigned)t->usage);
        return;
    }
    const VkClearColorValue value{{want.value, want.value, want.value, want.value}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    full_barrier(cmd, "rtao: before a blanked texture");
    vkCmdClearColorImage(cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
    full_barrier(cmd, "rtao: a texture blanked");
    if (told++ < 4)
        logf("vk: rtao: RX_VK_RT_BLANK: texture #%u (format %d, %ux%ux%u, %u layers, %u levels, usage %#x) cleared to %g before the lit "
             "draws, every frame",
             t->id, (int)t->format, t->width, t->height, t->depth, t->layers, t->levels, (unsigned)t->usage, want.value);
}

bool debug_view_wanted() { return rt_wanted() && (st().set.debug & (1 | 2 | 16)) != 0; }

bool debug_view(VkCommandBuffer cmd) {
    if (!rt_wanted()) return false;
    State& s = st();
    std::lock_guard lk(s.mu);
    const uint64_t now = texture_frame_no();
    Slot& sl = s.slots[rt_policy::slot(now)];
    if (!(s.set.debug & (1 | 2 | 16)) || s.game_ao_frame != now || !s.shown || !s.view_pipe || sl.frame != now) return false;
    const Slot::Target* scene = scene_now(s, sl);
    if (!scene || !scene->color || !scene->depth || !scene->color->image || !scene->depth->image) return false;
    Texture* color = scene->color;
    if (color->format != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || !(color->usage & VK_IMAGE_USAGE_STORAGE_BIT)) return false;
    const VkImageView dv = view_of(s, s.depth_views, scene->depth, scene->depth->format, VK_IMAGE_ASPECT_DEPTH_BIT, scene->depth_level,
                                   scene->depth_layer);
    const VkImageView cv = view_of(s, s.scene_views, color, VK_FORMAT_R32_UINT, VK_IMAGE_ASPECT_COLOR_BIT, scene->level, scene->layer);
    if (!dv || !cv) return false;
    struct Disturbed {
        ~Disturbed() { descriptors_disturbed(); }
    } disturbed;
    const VkDescriptorBufferInfo params{sl.params.buffer, 0, sizeof(AoParams)};
    const VkDescriptorImageInfo depth_info{s.point, dv, VK_IMAGE_LAYOUT_GENERAL}, shown_info{s.point, s.shown->view, VK_IMAGE_LAYOUT_GENERAL};
    const VkDescriptorImageInfo scene_info{VK_NULL_HANDLE, cv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[4]{};
    for (uint32_t i = 0; i < 4; i++) w[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}, w[i].dstBinding = i, w[i].descriptorCount = 1;
    w[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, w[0].pBufferInfo = &params;
    w[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[1].pImageInfo = &depth_info;
    w[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, w[2].pImageInfo = &shown_info;
    w[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, w[3].pImageInfo = &scene_info;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.view_pipe);
    vkCmdPushDescriptorSetKHR(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s.view_layout, 0, 4, w);
    vkCmdDispatch(cmd, (scene->width + 7) / 8, (scene->height + 7) / 8, 1);
    full_barrier(cmd, "rtao: the occlusion shown");
    if (s.set.debug & 16) {   // (the write path checked from the host's side too: the level cleared to magenta by a plain clear)
        const VkClearColorValue magenta{{1.0f, 0.0f, 1.0f, 1.0f}};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, scene->level, 1, scene->layer, 1};
        vkCmdClearColorImage(cmd, color->image, VK_IMAGE_LAYOUT_GENERAL, &magenta, 1, &range);
        full_barrier(cmd, "rtao: the check's clear");
    }
    return true;
}

}   // namespace mkwvk::rt
