// Window glass that lets rays through (vk_rt_glass.cpp, rt_glass_policy.h, docs/ray-tracing.md, Emission and openings). The scene makes an instance of a window program with instance mask 0
// while the live word `glasspass=all` says so; the emitters tell which programs are windows.
#pragma once

#include <cstdint>

namespace mkwvk::rt::glass {

/// The emitters (vk_rt_emitters.cpp pane_draw): a program whose flat panes are windows (a lit draw whose colour depends on the view), glowing now or not
void note_program(uint64_t program);
/// A program that is a window's glass whatever the mode (found by the emitters, named by `glassprog=`, or picked by `glasspick=`), and a geometry a pick found: for the emitters, which make an opaque glass
/// pane a light of the emissive list (vk_rt_emitters.cpp pane_draw, `glasspanes=`)
bool is_window_program(uint64_t program);
bool is_window_geometry(uint64_t geometry);
/// One instance the scene placed (vk_rt_scene.cpp place), for the census (`glasscensus=`) and the trial (`glasspanes=2`): what it is made from. `mask_note` is the class the draw gave it (vk_rt.h kOpaque, kCutout,
/// kFoliage ...), `shown` that the camera drew it this frame (not a remembered copy)
struct Placed {
    uint64_t program = 0, geometry = 0;
    uint32_t tris = 0;
    uint8_t mask = 0, mask_note = 0;
    bool skinned = false, terrain = false, cascade = false, late = false, shown = false;
};
/// Whether the census or the trial wants the instances (an atomic: asked at every placement)
bool collecting();
void note_placed(const Placed& p);
/// Whether the program is a window program (a lit draw of flat panes whose colour depends on the view): the scene takes its draws as instances though they write no depth (glassintake=0|1)
bool is_window(uint64_t program);
/// The scene, once a frame (vk_rt_scene.cpp scene_tlas): the control file's words are read; whether anything that sets an instance's mask changed since the frame before (the word, the
/// extra programs, a window program found), so that the instance store writes its rows again
bool poll();
/// The scene, for each instance it makes: it has mask 0 (the glass of a window program, under `glasspass=all`). Counted for the status line
bool passes(uint64_t program);
/// The scene, when something that an instance row was made from changed after the row was stored (a window geometry took a slot of its own: the row's instance custom index is the old shared one): the stored rows are written
/// again at the next frame, as for a changed rule
void rules_changed();
/// (ours) How many times what is glass changed (a pick, the words): the emitters' cache of a draw's islands is made again when it moves
uint64_t epoch();
/// The path mode's rays' instance mask (suncards): a change makes the stored rows be placed again, so that the count below is complete a frame later
void set_ray_mask(uint8_t mask);
/// The scene, for each instance it places: counted against the mask (taken by the old rays, 0x9f, and not by the new)
void note_mask(uint8_t instance_mask);
/// Instances this frame's choice leaves out, of those placed this frame; and the same for the frame that placed the most since the choice changed
void cards_counts(uint64_t* left, uint64_t* placed, uint64_t* left_max, uint64_t* placed_max);
/// The path mode's probe (vk_rt_path.cpp): whether the scene is to keep what each instance is (program, geometry, mask, triangles) for describe_scene_instance. Turning it on makes the stored rows
/// be placed again (poll says so), so the table is complete a frame later
void set_probing(bool on);
bool probing();
/// A `glasspick=x,y` not yet resolved (the word of the control file): its pixel as fractions; false when none
bool pick_pending(float* x, float* y);
/// The path mode saw instance `index` (0xffffffff: nothing) at the picked pixel: its program is added to the glass set and its key logged; the pick is done
void pick_resolve(uint32_t index);
/// The draw pick (the path mode's `glassdraw=x,y`: the pixel history named the lit draw that last wrote the pixel before the fog): its geometry (the scene's hash) is added to the glass set, for the emitters' draws of it. Logged
void pick_draw(uint64_t geometry, uint64_t program);
/// The scene, for each instance it places while probing: its row in the top level and what it was made from
void note_instance(uint32_t row, uint64_t program, uint64_t geometry, uint32_t mask, uint32_t triangles, char kind);
/// What note_instance kept for a row (false: none)
bool instance(uint32_t row, uint64_t* program, uint64_t* geometry, uint32_t* mask, uint32_t* triangles, char* kind);
/// The status line, every 600 presents: `vk: rt glass: ...`
void report();

}  // namespace mkwvk::rt::glass
