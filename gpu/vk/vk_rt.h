// (longshot) Ray-traced ambient occlusion (vk_rt.cpp, rt_policy.h): RX_VK_RTAO=1 darkens the scene's opaque colour by how
// much of the hemisphere over each pixel is blocked nearby, with rays traced against the frame's own geometry. A prototype:
// the geometry is the vertex draws' triangles, as transform feedback captures their clip positions (the buildings, the
// ground, the characters: capture_begin; RX_VK_RTAO_VERTEX=0 leaves them out), which is nearly all of it, and it is run
// with native mesh shaders. Where the game runs its task and mesh programs as compute (a GPU without mesh shaders, or
// RX_VK_MESH_SHADERS=compute), the mesh draws' triangles are taken too, as the mesh fallback's records hold them
// (vk_draw.cpp fallback_record); natively they are not in the structure, and cast nothing (in Kokiri Forest 23,000 of
// 350,000 triangles; none in a town or indoors). Both are unprojected to world space through the frame's camera
// (shaders/rt_extract.comp, rt_capture.comp) into one bottom-level acceleration structure built every frame, under a
// top-level one with a single instance. The occlusion takes the place of the game's own: the game makes a screen-space
// occlusion in an R8 image that its lighting reads (rt_policy.h kGameAoProgram), and with the switch those programs are
// not run. The triangles are the depth prepass's, so the structure is whole when the lighting's first draw reads that
// image: there (occlusion_break) a few rays a pixel are traced from the prepass's depth into a picture of the occlusion
// (shaders/rt_ao.comp: the scene's size or half of it, blended with the last frames'), smoothed (rt_ao_filter.comp) and
// written into the game's image (rt_ao_game.comp). One occlusion reaches the picture, through the game's own lighting;
// until the ray-traced one is there, and whenever it cannot be, the game's own is made as before. rt_policy.h's Shape
// has the quality steps. Nothing of it runs, no ray tracing or transform feedback extension is enabled, no vertex module
// is changed and no program of the game's is left out, unless it is asked for: the menu's Ray traced AO row (Off by
// default, after a restart), or RX_VK_RTAO=1 for one run.
#pragma once

#include <cstdint>
#include <cstdlib>

#include "vk_internal.h"

namespace mkwvk {

struct Texture;

/// The opt-in, read once at the start: the menu's Ray traced AO row (Off by default; a change applies after a restart), or
/// RX_VK_RTAO for one run (rt_policy.h option_step). 0: off; else the quality step, 1 Low to 4 Ultra
int rt_option();
/// Ray tracing was asked for: everything of it, the device's extensions, the vertex modules' capture and the game's own
/// occlusion left out, hangs on this
inline bool rt_wanted() { return rt_option() > 0; }
/// Whether the vertex programs' vertex modules capture the position they write here (vk_shader.cpp make_vertex_module): ray
/// tracing asked for, on a device with transform feedback. Such a module is other code to the driver than the plain one, so
/// every vertex program's pipelines and stage libraries are other ones too: the shader preparation's driver part is made
/// for one or the other (vk_draw.cpp warmed_stamp)
inline bool rt_captures() { return rt_wanted() && dev.transform_feedback; }

namespace rt {

/// A fallback mesh draw of the scene's depth prepass whose records are to become triangles: after its dispatches (vk_draw.cpp)
struct Geometry {
    uint64_t records = 0;         // the records buffer's device address (its header first)
    uint32_t words = 1;           // a record's words
    uint32_t position_lines = 0xFFFFFFFFu;   // Program::fallback_position_lines
    uint32_t groups = 0;          // the draw's mesh workgroups (0: not known; sizes the extraction's dispatch)
    uint32_t vertices_per_group = 1;
    uint32_t width = 0, height = 0;   // the targets' size
    uint64_t cameras[8]{};        // uniform buffers that may hold the camera block (rt_probe_policy.h camera_block), in the order to try
    int n_cameras = 0;
    bool cutout = false;          // its fragment stage can discard (Program::discards): left out of the structure
    Texture* color = nullptr;     // the draw's targets: the colour's level and layer, the depth's
    uint32_t level = 0, layer = 0;
    Texture* depth = nullptr;
    uint32_t depth_level = 0, depth_layer = 0;
};
/// The draw's records unprojected into this frame's triangles. Outside a pass. Nothing when the switch is off or the device
/// cannot trace, or the frame's camera is not known yet
void note_geometry(VkCommandBuffer cmd, const Geometry& g);
/// A vertex draw into a B10G11R11 target with a depth target (vk_draw.cpp rt_vertex_draw), before its pass
struct VertexDraw {
    bool prepass = false;        // it writes no colour: the depth prepass's, whose triangles are the structure's
    uint32_t width = 0, height = 0;   // the targets' size
    uint64_t cameras[8]{};            // as Geometry's
    int n_cameras = 0;
    Texture* color = nullptr;
    uint32_t level = 0, layer = 0;
    Texture* depth = nullptr;
    uint32_t depth_level = 0, depth_layer = 0;
    bool opaque = false;         // depth tested, and not blended where it writes colour
    bool depth_write = false;
    bool triangles = false;      // its topology is one whose capture is whole triangles (rt_policy.h captured_topology)
    bool captures = false;       // its program's vertex module captures the position (Program::captures_position)
    bool cutout = false;         // its fragment stage can discard (Program::discards, rt_policy.h spirv_discards): left out
    bool depth_halved = false;   // the vertex stages halve the depth range (the host's depth mode: Eden's ConvertDepthMode)
    uint32_t indices = 0;        // what it draws, when the stream says (0 for an indirect draw)
    uint32_t most_triangles = 0; // the triangles its capture holds at most (rt_policy.h captured_triangles; 0: not known, an indirect draw)
    uint64_t program = 0;        // its program's key, for RX_VK_RTAO_SCAN's log
    uint64_t vertices = 0;       // its first vertex buffer: what it draws, as a shadow map's draw of the same thing has it
    uint64_t identity = 0;       // what it draws, by its buffers, range and program (rt_policy.h piece_identity): the same in every frame
    uint64_t placed = 0;         // its own uniform block's address: which of its model's draws it is (0: none; rt_policy.h kKeepOwnBlock)
};
/// A captured draw's own part of the frame's capture
struct Capture {
    uint64_t offset = 0, bytes = 0;
};
/// The draw counted for the frame's scene, and true when its positions are to be captured: capture_begin once its pipeline is
/// bound in its pass, capture_end right after its draw call (transform feedback may not stay active past either). Captured:
/// a triangle draw of the depth prepass into the last frame's scene that writes depth, seen through this frame's camera, of
/// a program that captures, whose triangle count the stream says (the lit pass draws the same triangles again: counted only). where: its part of the frame's capture, given out here (a count kept on the GPU would have
/// each draw wait for the one before: transform feedback's counter buffer needs a barrier between two draws, so a pass each).
/// Ends the open pass at the frame's first such draw (the slot's buffers are cleared there)
bool note_vertex_draw(VkCommandBuffer cmd, const VertexDraw& v, Capture& where);
/// Around the draw call of a draw note_vertex_draw took: transform feedback into its part of the capture
void capture_begin(VkCommandBuffer cmd, const Capture& where);
void capture_end(VkCommandBuffer cmd);
/// A compute dispatch of the game's, after its descriptors are built (vk_draw.cpp dispatch): its program, the textures it
/// samples and the image it writes (nullptr: none, or more than one). True when it is one of the programs that make the
/// game's own occlusion (the first by its key, the blurs after it by reading what the one before wrote) and the ray-traced
/// occlusion takes its place this frame: the dispatch is then left out
bool game_ao_dispatch(uint64_t program, const Texture* const* sampled, size_t n_sampled, Texture* written);
/// The game's occlusion image among the textures a draw samples: the lighting's first draw that reads it this frame
/// (nullptr: none of them, or the frame's occlusion is done)
Texture* game_ao_sampled(const Texture* const* sampled, size_t n_sampled);
/// At that draw, outside a pass: the frame's acceleration structures built (or an earlier frame's taken), the occlusion
/// traced, blended and smoothed, and written into the game's image. False when it could not be (the reason is logged
/// once): the image then holds the game's own occlusion, or no occlusion if the game's programs were left out this frame
/// mask: the colour target that draw writes, the game's shadow mask (its level and layer): the sun's shadow is a channel of it
bool occlusion_break(VkCommandBuffer cmd, Texture* game_ao, Texture* mask, uint32_t mask_level, uint32_t mask_layer);
/// Ray-traced sun shadows were asked for too: the menu's Ray traced shadows row or RX_VK_RT_SHADOWS, with the occlusion on
/// (they share its structure and its rays' pass). A ray toward the sun from each pixel of the rays' picture; where it is
/// blocked, the sun's channel of the game's shadow mask is darkened, before the game blurs the mask and its lit passes
/// read it: the game's own shadows stay, and the contact shadows its shadow maps miss are added
bool shadows_wanted();
/// A depth-only draw, a shadow map's: its target and the uniform buffers that may hold its camera block. The sun's direction
/// is read from the camera its shadow maps are drawn through (rt_policy.h light_direction)
struct LightDraw {
    uint32_t width = 0, height = 0;
    const Texture* depth = nullptr;
    uint32_t layer = 0;
    uint64_t cameras[8]{};
    int n_cameras = 0;
    uint64_t vertices = 0;       // its first vertex buffer: what the game lets cast a shadow (rt_policy.h shadow_map_target)
};
void note_light_draw(const LightDraw& l);
/// The game's shadow mask among the textures a draw samples: the first draw that reads it this frame, after the lighting drew
/// it and before the game blurs it (nullptr: none of them, or the frame's shadows are done)
Texture* mask_sampled(const Texture* const* sampled, size_t n_sampled);
/// Ray-traced lamp shadows were asked for (RX_VK_RT_LAMPS, with the occlusion: rt_policy.h LampSet)
bool lamps_wanted();
/// The frame's shadow mask is followed: for the sun's shadows or the lamps'
bool mask_wanted();
/// A draw's first vertex storage block, which may be the game's list of lamps (rt_policy.h lamp_records): read once a frame.
/// True when it was the list, and the frame has it
bool note_lights(uint64_t address, uint64_t bytes);
/// At that draw, outside a pass: the mask's sun channel darkened where the frame's rays toward the sun were blocked, and
/// its lamps' channel where those toward the lamps were (RX_VK_RT_LAMPS)
bool shadow_break(VkCommandBuffer cmd);
/// The shadow maps' draws are wanted: for the sun's direction (its shadows, or the bounce light: what a surface outside the
/// picture is lit by), or for what the game lets cast a shadow (the sun's shadows' and the lamps' casters)
bool sun_wanted();
/// Ray-traced bounce light was asked for (RX_VK_RTGI, with the occlusion: rt_policy.h Bounce). One more ray a pixel in
/// the rays' pass finds the nearest surface and the light it sends back, from the last frame's lit picture; blended,
/// smoothed (shaders/rt_gi_filter.comp) and added to the lit scene at the first draw that samples it (bounce_apply),
/// times what each surface reflects. Nothing of the game's is changed for it: no buffer, no program, no image but the
/// scene's own colour
bool bounce_wanted();
/// A lit draw's lighting block (rt_policy.h kLightingStage: its first bytes, as the draw is bound them), once a frame:
/// the sun's colour is read from it. Nothing when the bytes are not the block's
void note_lighting_block(const uint8_t* bytes, uint64_t n);
/// At the first draw that samples the scene, outside a pass: the frame's bounce light added to the scene's colour, and
/// the scene kept, at the rays' pictures' size, for the next frame's bounce rays to read. False when the frame has none
bool bounce_apply(VkCommandBuffer cmd);
/// RX_VK_RT_BLANK (rt_policy.h Blank): the texture it names, when a draw samples it. nullptr: none asked, or not among them
const Texture* blank_sampled(const Texture* const* sampled, size_t n_sampled);
/// That texture cleared, every level and layer of it. Outside a pass
void blank(VkCommandBuffer cmd, Texture* t);
/// RX_VK_RTAO_DEBUG asks for a view over the scene (the occlusion alone, the normals, the write check)
bool debug_view_wanted();
/// The scene this frame, for that view: the last frame's scene target once this frame drew into it, nullptr until then
Texture* scene_target();
/// The view written over the scene's colour, at the first draw that samples it. Outside a pass
bool debug_view(VkCommandBuffer cmd);

}   // namespace rt
}   // namespace mkwvk
