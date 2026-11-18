// Ray tracing over the game's own frame: ambient occlusion and sun shadows written into the screen-space light
// mask the game's forward lighting samples, global illumination and reflections. Four parts, one file each, behind this
// interface (docs/ray-tracing.md):
//   vk_rt_scene.cpp  the scene's geometry as acceleration structures (bottom levels from the game's vertex and index
//                    buffers, a top level a frame)
//   vk_rt_mask.cpp   the frame's view (camera, depth, sun), and the AO / sun shadow pass over the mask
//   vk_rt_gi.cpp     global illumination
//   vk_rt_refl.cpp   reflections
//   vk_rt_lamps.cpp  lamp shadows
// OoT's frame (Kokiri Forest, v3.0.0-rc.3; docs/ray-tracing.md): a depth pre-pass into the scene's D32F; the game's
// SSAO as compute dispatches (171c34b219c9c1a5, then de8569e5db7cab73 / bf75a6300919b337 blurs) into R8 at half the scene's
// size; the sun's cascades (D16 1600 x 1600); an RGBA8 mask at the scene's size (R: AO, G: sun and character shadow, B: ~1)
// that 1e26755d8cb22dc8 / 99e9ef57bd48daa9 project the characters' shadows into, 3427a1dbefd5e02c the trees', and
// d8180bd8c6ecc77b combines; then the forward lighting draws, which sample that mask.
// Off unless the Graphics tab's Ray tracing rows or RX_VK_RT turn a part on: nothing here may cost a draw anything then (mode() is one load).
#pragma once

#include "vk_draw.h"
#include "vk_internal.h"
#include "vk_state.h"

namespace mkwvk {

struct Texture;
struct Program;
struct Stage;

namespace rt {

/// The parts on, read once: RX_VK_RT=<bits> when set (1 ambient occlusion, 2 sun shadows, 4 global illumination, 8 reflections,
/// 16 lamp shadows, 32 the lantern lights in the picture (ours, not #727's: needs 4; 63: all; 0: off), else the Graphics tab's Ray tracing rows (all off by default)
enum : int { kAO = 1, kShadow = 2, kGI = 4 };
enum : int { kDI = 32 };   // (ours, not #727's: vk_rt_di.cpp, rt_di_policy.h)
enum : int { kPath = 64 };   // (ours, not #727's: vk_rt_path.cpp, rt_pt_policy.h: the path-traced mode; the gate is rt_di::gate's, which leaves it as it is)
int mode();
inline bool on() { return mode() != 0; }
/// RX_VK_RT_DEBUG=<name>: a part's own debug picture instead of its result (each part names its own: "ao", "shadow", "gi",
/// "normal", "tlas", ...); "" when unset
const char* debug_view();

/// A draw's targets, as vk_draw.cpp's Targets has them (that struct is private to it)
struct DrawTargets {
    Texture* color[8]{};
    VkFormat color_format[8]{};
    uint32_t color_level[8]{}, color_layer[8]{};
    Texture* depth = nullptr;
    VkImageView depth_view = VK_NULL_HANDLE;
    VkFormat depth_format = VK_FORMAT_UNDEFINED;
    uint32_t depth_level = 0, depth_layer = 0;
    int n = 0;
    uint32_t width = 0, height = 0;
};

// ---- vk_rt_scene.cpp --------------------------------------------------------------------------------------------------
/// Every draw, before it is recorded (its pass may be open: record nothing here). The scene part takes the ones that are
/// the world's geometry (the depth pre-pass's, the skinned ones) and keeps what a bottom level needs
void scene_note_draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// (ours, not #727's) the scene's key of the geometry a draw makes (the hash of its vertex stream, index buffer and counts, the one the scene names an instance's geometry by: the glass probe's, the census's), 0 when
/// the scene would not make an instance of the draw (not a list of triangles, instanced, a layout it does not read). For the emitters, whose own geometry key is of another kind
uint64_t scene_geometry_hash(const NvnState& s, const DrawArgs& d);
/// (ours, not #727's) what the scene's intake did with the draw it was last asked about on this thread (vk_rt_scene.cpp scene_note_draw), for the pixel history and the draw pick (`glassdraw=x,y`): the program, the
/// geometry's hash, whether the draw was into the scene's colour or a cascade, lit, solid (depth write, not blended: what an instance is made from), late (after the top level was built: class 0x20), its state, the
/// reason the intake left it out when it did (rt scene's Reason: 255 none given), and what the scene holds of the geometry: 0 no instance this frame, 1 an ordinary one, 2 a late one
struct SceneDrawFacts {
    uint64_t program = 0, geometry = 0;
    uint8_t reason = 255, instance = 0;
    bool scene = false, cascade = false, lit = false, solid = false, late = false, dw = false, blended = false, known = false;
};
SceneDrawFacts scene_last_draw(uint64_t program);
uint8_t scene_instance_class(uint64_t geometry);
/// This frame's top level, built (or updated) on the first call of the frame. Call outside a render pass (end_pass first):
/// it records the builds into cmd. VK_NULL_HANDLE: none (no ray tracing on this device, nothing noted yet, a build failed)
VkAccelerationStructureKHR scene_tlas(VkCommandBuffer cmd);
/// Whether the device can trace at all (the extensions and features were there and enabled: vk_main.cpp)
bool scene_supported();
/// The bottom levels keep their triangles for a hit (VK_KHR_ray_tracing_position_fetch is on, they are built with
/// ALLOW_DATA_ACCESS): a shader with `#extension GL_EXT_ray_tracing_position_fetch : require` may call
/// rayQueryGetIntersectionTriangleVertexPositionsEXT(q, true, p) for the hit's three corners in object space; its geometric
/// normal in the world is normalize(cross(mat3(o2w) * (p[1] - p[0]), mat3(o2w) * (p[2] - p[0]))) with
/// o2w = rayQueryGetIntersectionObjectToWorldEXT(q, true), turned to face the ray. False: the shader must not declare it
/// The cut triangles are there (VK_EXT_opacity_micromap is on): a shader may, and for kCutout / kFoliage should, declare
/// `#extension GL_EXT_opacity_micromap : require` and pass gl_RayFlagsForceOpacityMicromap2StateEXT. False: it must not
/// Once a frame, at the game's present (vk_replay.cpp): the frame's notes end, what is unused is let go
void scene_present();
// The scene part's
/// An instance's mask in the top level, for a ray's cull mask: the solid world (static models, the terrain); what the game
/// draws with an alpha test (leaves, grass cards, fences: in the structure as whole triangles); the skinned characters
/// (those with an alpha test are kCutout). 0xff takes everything; kOpaque | kSkinned the solid world in view
/// kFoliage: the task/mesh draws that are cards (grass, flowers, ferns, the trees' leaves); only there when the game runs its
/// mesh shaders through the compute fallback (RX_VK_MESH_SHADERS=compute). They are cut by the alpha of the game's textures in
/// the structure itself (opacity micromaps), as kCutout's models are, FOR A SHADER THAT DECLARES THE CAPABILITY:
/// `#extension GL_EXT_opacity_micromap : require` and `gl_RayFlagsForceOpacityMicromap2StateEXT` among the ray's flags
/// (measured: without them this driver takes a card whole)
/// What only the sun's cascades drew this frame, three kinds, each with a bit a ray can take alone:
/// kCaster (0x80): the world out of the camera's view, solid: a model the scene's pre-pass has drawn before, and the cascades'
///   solid mesh draws (trunks). For the sun's rays, for reflections and what else looks behind the camera
/// kCascade (0x08), always with kCaster (0x88): the cascades' foliage cards, cut like kFoliage and two-sided: leaves as the
///   sun sees them, whatever the camera shows. Another level of detail than kFoliage's of the same plants
/// kBlocker (0x40): a model only the cascades draw and the camera's pre-pass never has: the game's shadow-only blockers (a
///   sheet over Hyrule Field's forest tunnel), and a caster the camera has not seen yet. For the sun's rays alone. The mask part's sun rays from a
///   receiver near the camera leave the class out (RX_VK_RT_BLOCKER_NEAR); the falling leaves are 0x48, kBlocker | kCascade, and stay in
/// The task/mesh draws of the scene that are not cards but solid geometry (Kokiri: the tree house's trunk, a rock arch, vines)
/// are kOpaque
/// kLate: static geometry that writes the scene's depth only after the lighting began (sheets over the paths), a frame late
enum : uint32_t { kOpaque = 0x01, kCutout = 0x02, kSkinned = 0x04, kCascade = 0x08, kFoliage = 0x10, kLate = 0x20, kBlocker = 0x40, kCaster = 0x80 };
bool scene_position_fetch();
bool scene_cuts();
/// The cut classes are cut by baked bits the rays test (vk_rt_hit.h, RX_VK_RT_ALPHA=1, where scene_cuts() is false): a shader built with
/// -DALPHA (shaders/rt_alpha.glsl) may take them, with the table and the bits as two storage buffers, rt::hit::table() and rt::hit::bits()
bool scene_alpha();
/// The materials of the top level's instances: a storage buffer of 4096 vec4 records, an instance's custom index
/// (rayQueryGetIntersectionInstanceCustomIndexEXT) the index of its own. rgb: the mean of the material's albedo texture, linear
/// (0.5 grey while it is not known: record 0, and any geometry whose lit draw has not been seen yet); a: that texture's mean alpha,
/// a cutout's coverage (1 when not known). VK_NULL_HANDLE until the first top level was built; bytes: its size
VkBuffer scene_materials(VkDeviceSize* bytes = nullptr);
/// (scene_materials' second block, records 4096 to 8191: a material's emission, record 4096 + its slot. rgb: the light it gives
/// off, linear, to add as is to a hit's lit colour, in the albedo's scale (a white surface under light 1 is 1); a: 1 where the
/// material is known to glow, else 0 and rgb 0. bytes counts both blocks: 131072)
/// After a draw was recorded (its pass still open: end_pass(cmd) first), as mask_after_draw: the scene part's debug picture
/// (RX_VK_RT_DEBUG=tlas, tlasn, tlasd, tlasi: shaders/rt_scene_debug.comp), over the scene's colour once its opaque draws are in
void scene_after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// After a native mesh draw (vk_draw.cpp): whether the scene part wants its triangles this frame (its bottom level is due to be
/// built again). Then vk_draw.cpp runs the program's compute fallback for the capture alone, drawing nothing, between
/// scene_note_draw and scene_after_draw of that variant. Asked once a draw: the answer is cleared
bool scene_mesh_capture_wanted();
/// The capture of a mesh draw did not run (its fallback was not ready, or left out): what scene_note_draw noted of it is dropped
void scene_mesh_drop();
/// A draw whose vertex rule the scene part does not know (particles, instanced models of another family), by transform
/// feedback (VK_EXT_transform_feedback): after such a draw is recorded, scene_xfb_wanted(p) says once whether its positions are
/// wanted this frame. Then vk_draw.cpp binds a pipeline of the same state whose vertex module is scene_xfb_module(p) (the
/// program's own vertex stage with its position captured; null until read from the program cache), turns the rasterizer off,
/// calls scene_xfb_begin(cmd) (false: no room), records the same draw again and calls scene_xfb_end(cmd), which ends the
/// pass and turns the captured clip positions into the draw's triangles. scene_xfb_drop(): the capture did not run
bool scene_xfb_wanted(const Program& p);
/// (vk_progcache.cpp program_cache_save) A program just translated, its stages' SPIR-V still in memory: the scene part keeps
/// the vertex stage of the ones it may capture by transform feedback, so their capturing stage is made on their first draw
/// and not only once the program cache's file has them
void scene_program_translated(const Program& p, const std::vector<std::vector<uint32_t>>& spirv);
VkShaderModule scene_xfb_module(const Program& p);
/// (ours, not #727's) The cloth capture's vertex stages of the given programs (key, variant), made at once from the program cache on the calling thread: how many are ready after. The preparation's and the play's start (vk_rt_cloth.cpp)
size_t scene_xfb_prepare(const std::vector<std::pair<uint64_t, uint64_t>>& programs);
/// The capturing stage made for the program, none asked of the cache: null when not made
VkShaderModule scene_xfb_prepared(const Program& p);
bool scene_xfb_begin(VkCommandBuffer cmd);
void scene_xfb_end(VkCommandBuffer cmd);
void scene_xfb_drop();
/// vk_main.cpp create_device, only with RX_VK_RT set: the ray tracing extensions asked for when the device lists them all
/// (VK_KHR_acceleration_structure, VK_KHR_ray_query, VK_KHR_deferred_host_operations), their feature structures chained for the
/// query and the device, what is not used of them turned off after the query, and their functions loaded once the device is made
void scene_device_extensions(std::vector<const char*>& want, const std::vector<VkExtensionProperties>& all);
void scene_device_features(void**& tail);
void scene_device_features_checked();
void scene_device_made();
/// vk_memory.cpp: the usage added to the buffers guest memory is seen through (the imported pools and their VRAM mirrors), so
/// that bottom levels are built from the game's vertex and index buffers in place; 0 when the device does not trace
VkBufferUsageFlags scene_buffer_usage();

// ---- vk_rt_mask.cpp ---------------------------------------------------------------------------------------------------
/// The frame's view, for every part: taken from the scene's draws (vk_temporal.cpp's rule: the vertex stage's uniform
/// buffer 3 holds the view-projection at 0x30, row major, clip = M * position)
struct View {
    bool valid = false;
    uint64_t frame = 0;                 // (texture_frame_no() when taken)
    float view_proj[16]{};              // (world to clip, this frame, as drawn)
    float inv_view_proj[16]{};          // (clip to world)
    float prev_view_proj[16]{};         // (the frame before's; this frame's when there was none)
    float eye[3]{};                     // (the camera's place in the world)
    float sun[3]{};                     // (towards the sun, world space, unit length)
    bool sun_known = false;
    Texture* depth = nullptr;           // (the scene's depth target)
    uint32_t width = 0, height = 0;     // (the scene's size)
    // the pieces the view-projection is made of, row major: world to view (the camera looks down -z,
    // y up), view to clip (OpenGL's: clip z from -w to w, the depth buffer holds z / w * 0.5 + 0.5), and the upscaler's
    // sub-pixel jitter in it (clip space: what the picture's centre is moved by, as vk_temporal.cpp's Camera::jitter; 0
    // without DLSS / FSR). view_proj and prev_view_proj are as drawn, jitter included: a depth texel of the frame goes back
    // to the world through inv_view_proj exactly, and a world point lands in the frame before's texels through prev_view_proj
    float view_mat[16]{};
    float proj[16]{};
    float jitter[2]{}, prev_jitter[2]{};
    float near_z = 0;                   // (the projection's near plane, 0 when it does not read as a plain perspective one)
    // (the game shadows the sun in this scene: its mask's combine wrote the cascades' shadow, as of the last frame's combine.
    // False inside (the Deku Tree): no sun there, and `sun` is still the last area's)
    bool sun_shadows = false;
    // A screen texel (x right, y down, at its centre) and its depth: uv = (texel + 0.5) / size,
    // clip = (uv.x * 2 - 1, 1 - uv.y * 2, depth * 2 - 1, 1), world = inv_view_proj * clip, then / w (shaders: row_major)
};
const View& view();
void mask_note_draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// After a draw was recorded (its pass still open: end_pass(cmd) before recording anything else). The mask part acts after
/// the draw that completes the light mask
void mask_after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// After a dispatch was recorded (the game's SSAO is compute)
void mask_after_dispatch(VkCommandBuffer cmd, const NvnState& s, const Program& p);
/// (ours, not #727's) The light mask of this frame (the combine's target: R the game's ambient occlusion): the path-traced mode reads it at the fog's composite; false: the combine has not drawn this frame
bool mask_target(Texture** tex, uint32_t* level, uint32_t* layer);
/// (RX_VK_RT_AO_INTO_SSAO) before the light mask's combine is recorded: the traced AO into the game's SSAO image
void mask_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// a compute dispatch that writes one storage image (its texture, level, layer): true when it is the game's SSAO and is left
/// out, the traced AO standing in for it (vk_rt_mask.cpp)
bool mask_ssao_stand_in(uint64_t key, Texture* out, uint32_t level, uint32_t layer);
void mask_present();

// ---- vk_rt_gi.cpp -----------------------------------------------------------------------------------------------------
void gi_note_draw(const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
void gi_after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
void gi_after_dispatch(VkCommandBuffer cmd, const NvnState& s, const Program& p);
void gi_present();
// The bounce light's way into the game's lighting programs (rt_gi_spirv.h, docs/ray-tracing.md):
/// A fragment stage's SPIR-V as read from the program cache, before its module is made (vk_progcache.cpp). With the GI bit
/// the term is added where the program has the hemisphere ambient; true: added, and the program takes set 1 (Program::rt_gi)
bool gi_patch_fragment(std::vector<uint32_t>& spirv);
/// Set 1 of a program whose fragment stage has the term (vk_draw.cpp ensure_layout): one combined image sampler
VkDescriptorSetLayout gi_set_layout();
/// Before a draw is recorded, with the recording (its pass may be open: the gi part ends it when it records something)
void gi_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// After a draw's own descriptors are bound, for a program with Program::rt_gi: its set 1
void gi_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);

// ---- vk_rt_refl.cpp ---------------------------------------------------------------------------------------------------
// RX_VK_RT bit 8: ray-traced specular reflections. A ray is traced inside the game's lit programs,
// at their specular environment lookup (rt_refl_spirv.h, docs/ray-tracing.md), along the lookup's own reflection vector
enum : int { kRefl = 8 };
/// A fragment stage's SPIR-V as read from the program cache, after gi_patch_fragment and before its module is made
/// (vk_progcache.cpp). With the bit, the traced lookup is linked in where the program has the specular environment lookup;
/// returns the descriptor set the program then takes for it (Program::rt_refl: 2 after gi's term, else 1), 0: left alone
uint32_t refl_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi);
/// That set of a program with the traced lookup (vk_draw.cpp ensure_layout)
VkDescriptorSetLayout refl_set_layout();
/// Before a draw is recorded, with the recording (its pass may be open: ended here when something is recorded)
void refl_before_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawArgs& d, const DrawTargets& at);
/// After a draw's own descriptors are bound, for a program with Program::rt_refl: its set
void refl_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at, bool skip = false);   // (skip, ours, not #727's: the path-traced mode covers this draw's pixels, its lookup is the game's: the block's slot 0, "off")
/// (ours, not #727's) Whether a lit draw's reflection is not traced because the path-traced mode lights its pixels itself (vk_rt_path.cpp): the mode is on and shown, `reflskip` is 1, and the draw stores guides
bool refl_draw_skipped(const NvnState& s, const Program& p, const DrawTargets& at);
/// (ours, not #727's) The reflections' rows and limits as a text (the Graphics tab's rows, the roughness limits they set): the path mode's first status line
std::string refl_rows_text();
/// After a dispatch was recorded: RX_VK_RT_DEBUG's reflection pictures go over the scene's colour
void refl_after_dispatch(VkCommandBuffer cmd, const NvnState& s, const Program& p);
/// (ours, not #727's) The water's game lighting taken out (rt_water_spirv.h, docs/ray-tracing.md, Water). A water program's fragment module as patched by the others, made again with the game's light terms zero: Stage::module_water,
/// the table beside the program (vk_rt_path.cpp); false: not a water program, the mode is off, or the patch found nothing
bool water_module(Program& p, Stage& st, const std::vector<uint32_t>& spirv);
/// A water draw: whether it draws with the patched variant now (the path-traced mode on and shown, `waterlight=1` and the Path tracing: water row on the mode's lighting, the variant made and not refused); counted by program
bool water_choice(const Program& p);
/// The water variant's marks on a copy of the draw's state (a field a draw does not read: no member of the stamped structures), and the variant's module of a program (null: none)
void water_mark(NvnState& s);
bool water_marked(const NvnState& s);
VkShaderModule water_variant(const Program& p);
/// The water variant's pipeline or library of program p was refused by the driver (result r): the unpatched program is drawn from now on, one log line
void water_failed(const Program& p, int r);
/// The water draws since the last call by program: what the patch found, the draws a frame with the variant and with the game's lighting, and why the game's
std::string water_report();
/// (ours, not #727's) The preparation and the mode's pipelines. A program the mode patched (guides, reflection, lamp or GI lookup, a water variant) has other modules than the game's: its pipelines are other ones in the pipeline cache (keyed by the module's code),
/// made when the preparation loaded the program with the mode in its environment (RX_VK_RT with bit 64), else at first sight in play
bool program_patched(const Program& p);
/// The guide patch found a specular lookup in the program's fragment module and no diffuse environment lookup (the forward-lit family's mark: its ambient is baked in the vertex attributes)
bool guides_no_diffuse(uint64_t key);
/// (ours, the emission guide, rt_guide_emission.h) A lit program whose fragment module stores its own emission term into the guide set's fourth image; else why not (the patch's reason, "" when it was never a lit program with guides)
bool guides_emission_program(uint64_t key, std::string* why = nullptr);
std::string guides_emission_summary();
/// The guide image sets made since the start by scene size ("1280x720 1, 128x128 0"): one each, and no more, when the guides follow the main scene alone
std::string guides_sets_made();
/// The surface layers' draws that stored into the real guides since the start
uint64_t guides_layer_real();
void precompile_report(size_t notes, size_t patched);
void precompile_variants_report(size_t built);   // (the water programs' variants the preparation built)

// ---- vk_rt_lights.cpp -------------------------------------------------------------------------------------------------
/// The game's local lights (lamps, torches, the fairy), from the list it gives every lit draw (rt_lights_policy.h). RX_VK_RT_LIGHTS=1
/// reads them, on its own; nothing here runs without it (lights_on() is one load). RX_VK_RT_LIGHTS_LOG=<n> logs every n-th frame's list
int lights_mode();
inline bool lights_on() { return lights_mode() != 0; }
/// Every draw, before it is recorded (vk_draw.cpp, just before the other parts are told): the frame's list is read at the first draw into the
/// scene's colour and D32F targets that has it; the draw's own targets are passed as vk_draw.cpp has them
void lights_note_draw(const NvnState& s, const Program& p, uint32_t colours, VkFormat colour_format, VkFormat depth_format);
/// The frame's list for a pass: a storage buffer of shaders/rt_lights.glsl's records (a uvec4 header whose x is the count, then up to
/// 64 records of 80 bytes), uploaded into cmd when the list changed since the last call, with a barrier after. Call outside a render pass.
/// buffer VK_NULL_HANDLE: no list seen yet, or the switch is off. frame: the frame the list was read in (older than the pass's own frame:
/// the game gave none since). The buffer is the part's for the run, as the scene's materials are
struct Lights {
    VkBuffer buffer = VK_NULL_HANDLE;
    uint32_t count = 0;
    uint64_t frame = 0;
    /// (ours, not #727's: the light grid of the lights we make, rt_light_grid.h, shaders/rt_lights.glsl rt_grid_*: one storage buffer, a header of 0 words' size while there are none)
    VkBuffer grid = VK_NULL_HANDLE;
};
Lights lights(VkCommandBuffer cmd);

// ---- vk_rt_lamps.cpp --------------------------------------------------------------------------------------------------
// RX_VK_RT bit 16: ray-traced lamp shadows. A ray is traced inside the game's lit programs, at the end of the lamp path of their light
// loop (rt_lamp_spirv.h, docs/ray-tracing.md, Lamp shadows), from the pixel to the lamp, and scales that lamp's colour
enum : int { kLamp = 16 };
/// A fragment stage's SPIR-V as read from the program cache, after gi_patch_fragment and refl_patch_fragment and before its module is
/// made (vk_progcache.cpp). With the bit, the lamp's visibility is linked in where the program has a lamp loop of the shape the
/// recogniser knows; returns the descriptor set the program then takes (Program::rt_lamp: after gi's and the reflections'), 0: left
/// alone. refl_set: what refl_patch_fragment returned for this module (0: none)
uint32_t lamps_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi, uint32_t refl_set);
/// That set of a program with the lamp visibility (vk_draw.cpp ensure_layout)
VkDescriptorSetLayout lamps_set_layout();
/// Before a draw is recorded, with the recording (its pass may be open: ended here when something is recorded)
void lamps_before_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);
/// After a draw's own descriptors are bound, for a program with Program::rt_lamp: its set
void lamps_bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);


// ---- vk_rt_path.cpp (ours, not #727's) --------------------------------------------------------------------------------------
/// RX_VK_RT bit 64 (the path-traced mode: rt_pt_policy.h): a lit draw's light block and environment cube are read once a frame (vk_draw.cpp calls pt_note_draw beside the lamp list's note)
inline bool pt_on() { return (mode() & kPath) != 0; }
void pt_note_draw(const NvnState& s, const Program& p);

// ---- vk_rt_guides.cpp (ours, not #727's) -----------------------------------------------------------------------------------
// The guide buffers: the shading normal, the roughness, the diffuse albedo and F0 the lit programs store beside their colour (rt_guide_policy.h, docs/ray-tracing.md, Guide buffers)
/// A fragment stage's SPIR-V as read from the program cache, after the lamps' patch and before its module is made (vk_progcache.cpp). With the guides on, the stores are added where the program
/// has the cube lookups; returns the descriptor set the program then takes (Program::rt_guide: after the sets the other parts took, 0: left alone)
uint32_t guides_patch_fragment(std::vector<uint32_t>& spirv, bool after_gi, uint32_t refl_set, uint32_t lamp_set, uint64_t key = 0);
/// That set of a program with the stores (vk_draw.cpp ensure_layout)
VkDescriptorSetLayout guides_set_layout();
/// Before a draw is recorded, with the recording (its pass may be open: ended here when something is recorded)
void guides_before_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);
/// After a draw's own descriptors are bound, for a program with Program::rt_guide: its set (the images for an opaque lit draw into the scene, a scratch one else)
void guides_bind_set(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawTargets& at);
/// (ours) Whether guides_bind_set binds the real set for this draw: an unblended lit draw into the scene of a frame whose guides are cleared (its pixels store guides)
bool guides_store(const NvnState& s, const Program& p, const DrawTargets& at);
/// Once a frame, at the game's present: the status line
void guides_present();
/// The guides are on (RX_VK_RT_GUIDES, or the lantern lights' deferred way wants them); one load after the first call
bool guides_on();

} // namespace rt
} // namespace mkwvk
