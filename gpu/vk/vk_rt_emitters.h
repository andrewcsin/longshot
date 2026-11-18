// Emitter lights (docs/ray-tracing.md, Emitter lights): lights of our own for what the game draws as glowing and gives no lamp: the lanterns' bulbs (an
// unlit ball the game blends into the scene, rt_emitters_policy.h has the rule and the numbers). They join the game's lamps in rt::lights()
// (vk_rt_lights.cpp), as sphere records marked as ours, and are shown in the Ray tracing: view row's Lamps picture (RX_VK_RT_SHOW_LAMPS=emitters).
// RX_VK_RT_EMITTERS=<0|1> (1 by default when RX_VK_RT_LIGHTS is on), RX_VK_RT_EMITTER_GAIN (the start of the Ray tracing: lantern light row, F5 / F6), _CUTOFF, _RANGE, _KEEP, _MAX, _LIST, RX_VK_RT_BULB_RADIUS, RX_VK_RT_GLOW.
#pragma once

#include <string>
#include <vector>

#include "rt_emitters_policy.h"
#include "vk_rt.h"
#include "vk_shader.h"

namespace mkwvk::rt::emitters {

/// The switches, read once
const rt_emitters::Tuning& tuning();
/// The path-traced mode is on: the game's lamps are not used in it, so a flame next to one is kept (the control file's `flamelamp=1` does the same). To be called by whoever turns the mode on or off
void set_path_mode(bool on);
inline bool wanted() { return tuning().on; }
/// A draw into the scene's colour (vk_rt_scene.cpp scene_note_draw, before it is recorded): a light when it is a bulb. Called with the switch on only
void draw(const NvnState& s, const Program& p, const DrawArgs& d, bool skinned);

/// The scene's camera at `frame` (vk_rt_scene.cpp scene_tlas): another area (the camera jumped, or frames passed with no scene) lets every light go
void camera(const float eye[3], uint64_t frame);

/// The frame's light grid for the passes (vk_rt_lights.cpp uploads it): the lights made, with their fades and the live gain, and the grid they are entered in (rt_light_grid.h, docs/ray-tracing.md,
/// Light grid). `io` says what the caller has (the versions) and is given what changed: the lights' region when their colours or numbers did, the header, table and index list when the grid
/// was rebuilt. Updated once a frame, however often the passes ask; `lamps` are the game's lamps, which a bulb or a glass near one leaves out
struct GridFrame {
    uint64_t lights_version = 0, grid_version = 0;   // (in: the caller's; out: the current)
    bool lights_changed = false, grid_changed = false;
    uint32_t capacity = 0, count = 0;                 // (the region's size in lights, and the lights in it)
    std::vector<uint32_t> head, lights, table, indices;
    uint64_t panes_version = 0;   // (the pane region: rt_light_grid.h, shaders/rt_lights_panes.glsl; written when the set of lights or their panes changed)
    bool panes_changed = false;
    std::vector<uint32_t> panes;
    uint64_t emissive_version = 0;   // (the emissive region: rt_emissive.h, written after the pane region)
    bool emissive_changed = false;
    std::vector<uint32_t> emissive;
};
void grid_frame(const std::vector<rt_lights::Lamp>& lamps, GridFrame& io);
/// `panes=point` (the control file, live; rt_emitters::Live): the Lamps picture and the deferred way send a pane's shadow ray to a point of one of the group's real panes
bool panes_point();
/// The DRAW just made by `program`, for the path mode's emission records (vk_rt_scene.cpp window_emission asks right after emitters::draw, on the same thread): it gave window panes and no lantern's glass,
/// its glow is on now by the same rule that makes it a light (dim by day: off), and the bound of the class per channel (the folded upper bound times 1.25); `withheld`: none of its panes (islands) is a
/// plane or its folded colour is above the bound, so this draw's geometry is not flagged (the 7b79f cloth)
struct WindowState {
    bool known = false, on = false, withheld = false;
    float value[3]{};   // (the surface's emission value, an estimate: the folded colour times the pane share; a lantern's glass: its bulb's power spread over it)
};
WindowState window_state(uint64_t program);
/// A flip-book flame's sprites, evaluated on the GPU every frame (docs/ray-tracing.md, The flame as drawn this frame): for each live sprite the draw makes, the scene (vk_rt_scene.cpp flame_sprite_note, asked after
/// emitters::draw on the same thread) queues a compute job that reads the flame's texture array at the sprite's flip-book layer over its quad's texture coordinates, through the colour ramp and the opacity of the
/// fragment stage, and writes the mean `c a` times `gain` (the stack's transmittance) into the sprite's record, `slot`
struct SpriteJob {
    uint32_t slot = 0;
    float layer = 0, in4[4]{}, in5[4]{}, in12[4]{}, uv[4]{}, opacity = 0, gain = 1;
};
bool sprite_jobs(uint64_t program, std::vector<SpriteJob>& out);
/// The material slots reserved for the sprites' records (`first`, `count` of them), told once by the scene; until then no sprite is a light
void set_sprite_pool(uint32_t first, uint32_t count);
bool sprite_pool_wanted();
/// A flame the game draws as a mesh, named by the control file's `flameprog=<key>` and not of the flip-book family (the torch's program a2debe06673a442c; docs/ray-tracing.md, The flame as a mesh, with its colour
/// measured): the draw's triangles are the light's, and its colour is what the draw adds to the picture, measured by the path pass's hook (vk_rt_path.cpp flame_measure_hook: the scene's colour before the
/// draw and after it, the mean of the rise over the pixels the draw changed, written into the light's record `slot`). `measure_wanted`: a program is named and the flames are on (a cheap test for the hook);
/// `measure_take`: the DRAW just noted by `program` (on the same thread) made a measured light, its slot (taken once); `measure_result`: what the pass measured, read back some frames later, for the light's
/// ranking and the status line
/// (`flamecensus=2` counts every blended draw into such a target too, with the target's size)
/// A draw into a target that is not the scene's colour (vk_rt_scene.cpp scene_note_draw, before it is recorded): a program `flameprog=` names is looked at all the same, for a flame the game draws into a particle layer
/// and composites after (the stick's: program ada8fb4146e75f6d is the composite, the flame's own draws go into the layer). Nothing else of such a draw is looked at
void draw_offscreen(const NvnState& s, const Program& p, const DrawArgs& d, bool skinned, uint32_t width, uint32_t height, uint32_t format);
/// The path pass's counter of pixels that a light of the grid's stand-in list or the game's lamps gave light to (the reservoir's), once a frame it is read back: for the census's total of light not from the emissive list
void note_stand_in_pixels(uint64_t pixels);
/// The picture's level (the game's mean luminance over the covered pixels) and the luminance a window pane passes (the sun's half and the sky's half, before the pane's share): what the emissive cell lists' cut and a window's weight in them follow
void note_picture(float level, float sun_luma, float sky_luma);
/// (ours) The emission census: a draw the scene's intake turned away before the emitters' look, and why (a program that never appears in the census was turned away here or never drawn)
void note_not_scene(const Program& p, const char* why);
/// (ours, sunpass and the emission guide) The words and the set: sunpass=1; a confirmed opening's object block and the instance's world box (the intake asks, once an instance); emitguide=0 from the path's words
bool sun_pass_on();
bool sun_pass_active();
bool sun_passes_box(uint64_t object_block, const float lo[3], const float hi[3]);
void note_sun_instance();
void set_guide_on(bool on);
bool measure_wanted();
/// The flame lights' own words (the control file's `flamehold=`, `flamegain=`): whether a flame mesh's light is held while covered and while unseen
bool flame_hold();
/// `need`: the pixels a frame must change for its mean to replace the light's record (the share kPartial of what a fully visible flame changes, scaled by the mesh's projected area now): fewer and the last record stands
/// `rect`: the draw's mesh on the target in fractions of its width and height (x0 y0 x1 y1, rows down), `area` its projected area in pixels of the scene's size (the group of draws whose rectangles overlap is measured
/// together, vk_rt_path.cpp); a steady draw is not asked for in most frames
bool measure_take(uint64_t program, uint32_t* slot, uint32_t* need, float rect[4], float* area, bool* behind);
/// (ours, the EMISSION GUIDE) The draw `measure_take` just handed out is measured on the guide image (the program's own emission term), not on the scene's colour: asked right after it, on the same thread
bool measure_is_guide();
/// (ours, the unlit card route) The same for an opaque unlit draw: measured by the colour it wrote, not by a rise
bool measure_is_after();
void measure_result(uint32_t slot, const float rgb[3], uint32_t pixels, uint64_t frame, float group_area);
/// The scene, after a lit draw's material is settled (vk_rt_scene.cpp material_note): the material slot of the geometry the lights this draw made stand on, and whether that slot has an emission
/// record (the glow family's, or a window's own): the emissive list (rt_emissive.h) says so, the path mode reads the slot's record or its measured mean for the value
void note_draw_slot(uint32_t slot, bool has_record, bool estimate);
/// The draws withheld so far, one per program with the numbers of the first (the status line of the windows' records)
std::string withheld_summary();
/// `relcut=<share>` is on: the passes' hook gives the light block of the lit draws to note_light_block (once a frame), which reads the sun's colour and the ambient: the scene's light now
bool wants_light_block();
void note_light_block(const NvnState& s);
/// The grid buffer's size in bytes (the header, the lights' region, the largest table and index list)
uint64_t grid_bytes();
/// How many lights are held
uint32_t held();
/// How many of them are in the light grid the passes read (the lantern lights in the picture, vk_rt_di.cpp, say so in their status line)
uint32_t in_grid();
/// The full list of the held lights is told every n-th frame (RX_VK_RT_EMITTER_LIST; the lamp shadows' control file's `list=<n>`; 0: never), with what becomes of each:
/// in the grid, a game lamp of its own, merged (rt_emitters_report.h)
void set_list_every(uint32_t frames);

}   // namespace mkwvk::rt::emitters
