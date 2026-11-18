// The path-traced mode (vk_rt_path.cpp, rt_pt_policy.h, shaders/rt_pt.comp, docs/ray-tracing.md, Path-traced mode; design: work/rt/research/design-path-traced-mode.md): RX_VK_RT bit 64. Ours, not #727's.
// P0 (RX_VK_RT_PT=probe) measures; P1 (RX_VK_RT_PT=sun, the default with the bit) draws the first picture. Three hook lines outside this file: vk_draw.cpp calls pt_note_draw beside the lamp list's note
// (the light block and the environment cube are read from a lit draw's bindings), vk_rt_guides.cpp (ours) calls at_fog and after_draw (the fog's composite into the scene is where the pass runs,
// the frame's first draw after it is where the fog is measured), and guides::on() wants the guides.
#pragma once

#include "vk_rt.h"
#include "vk_rt_guides.h"

namespace mkwvk::rt::path {

/// RX_VK_RT bit 64, and the mode (RX_VK_RT_PT) is not `off`. One load after the first call
bool wanted();
/// At the fog's composite into the scene (vk_rt_guides.cpp guides_before_draw, before the lantern lights' deferred pass, which adds on top of the picture until the sun and the lights are one picture, P2),
/// with this frame's guides: the pass runs, outside a render pass (ended here)
void at_fog(VkCommandBuffer cmd, const DrawTargets& at, const guides::Images& guides);
/// The path-traced picture of this frame lights its pixels with the grid's lights and the game's lamps (bit 64, lights on, the picture shown): the lantern lights' deferred pass stands aside (vk_rt_di.cpp
/// deferred_at_fog), it would add the same light on top. Counted by the status line
bool replaces_lanterns();
/// Every draw's top (vk_rt_guides.cpp guides_before_draw): the first draw into the scene after the fog's composite is where the fog's effect on the colour is measured (outside a render pass: ended here)
void after_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);
/// Every draw's top, with its target (vk_rt_guides.cpp guides_before_draw, beside after_draw): the late layers. A draw that writes colour into the scene and stores no guides (not a lit program, or a blended one) after
/// the guided ones is a late draw; before the first of a frame the scene's colour is copied (the pass is ended here, a compute copy, the pass goes on), and the late probe's groups are made. A guided draw after the copy
/// leaves the frame's rule off. docs/ray-tracing.md, Path-traced mode, Late layers
void before_late_draw(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);
/// The late layers' rule for surface layers is on (`latesurface=1|2`, 2 the default): a blended lit draw that paints over the depth (rt_guide_policy.h surface_layer) marks its pixels in the surface marker
int late_surface();
/// (ours) layerguides=0|1 (default 1): a surface layer of class 1 stores into the real guides
int layer_guides();   // (layerguides: 0, 1 the decals' class, 2 the depth-writing alpha layers' too)
/// (ours) The path-traced mode's own light estimator at a bounce hit (emitsample: the emissive list through its sampler), for the reflection buffer's hits to use the same: true when the mode runs with emission and
/// emitsample on; out: {the candidates drawn, the cut, the glow strength, the emission gain, the luminance clamp, tinted records are emissions (0|1)}
bool hit_estimator(float out[6]);
/// (ours) The reflection debug views of the path-traced control file (`view=reflection|reflhit`): 0 none, 1 what the reflection rays returned at each pixel, 2 the hit's parts apart; the reflection buffer
/// (vk_rt_refl_buf.cpp) draws them over the scene's colour. They need the mode on (RX_VK_RT bit 64) and RX_VK_RT_REFL_WAY=buffer
int reflection_view();
/// (ours) The sky the mode's last pass used for a ray that escapes (rt_pt.comp sky_radiance): the environment cube's view (or the stand-in), its decode (s, k, the level, 0) and the sky's colour and gain (rgb, w), for the reflection
/// buffer's views. False when the mode has not run a pass in the last three frames
bool sky_for_views(VkImageView* cube, float decode[4], float sky_colour[4], bool* has_cube);
/// (ours) Whether the water draws with its patched variant now: the path-traced mode on and shown, waterlight=1 and the Path tracing: water row on the mode's lighting
bool water_mode_now();
/// A lit draw of a program with the traced reflection: its reflection is not traced, the mode lights the pixels itself (vk_rt.h refl_draw_skipped)
bool reflection_skipped(const NvnState& s, const Program& p, const DrawTargets& at);
/// A lit draw's bindings: the light block (the sun's colour, the cube's decode) and the environment cube are read once a frame (called from vk_draw.cpp beside the lamp list's note)
void note_draw(const NvnState& s, const Program& p);

}  // namespace mkwvk::rt::path
