// The exact alpha test of the scene's rays on a device with no opacity micromaps (docs/ray-tracing.md, Cut-outs without micromaps; rt_alpha_exact_math.h): where the baked
// bits (vk_rt_hit.h) cover a cell, the ray looks at the game's texture itself, at the candidate's own point, as an any-hit shader would. This part keeps, for each instance of the
// top level that has bits, a record of where its triangles' texture coordinates and its texture's slot in the bindless table (vk_rt_bindless.h) are, in a buffer the ray
// shaders read (shaders/rt_alpha.glsl's rt_alpha_exact). RX_VK_RT_ALPHA_EXACT=0|1 (default 1 with RX_VK_RT_ALPHA=1), RX_VK_RT_ALPHA_CTL=<file> for the live words. Nothing here
// runs or is made without RX_VK_RT_ALPHA=1; it needs neither RX_VK_RT_HIT nor its records.
#pragma once

#include "vk_rt_hit.h"

namespace mkwvk::rt::alphax {

/// The exact test is wanted and the bindless table can be had: the shaders of its variants are used (their pipelines have the table's set), the live words flip it
bool variants();
/// The frame starts (hit::begin): last frame's records are forgotten
void begin(uint64_t frame);
/// A cut-out draw (hit::cut's key and source) is used this frame: its record is made, once a frame
void note_cut(uint64_t key, const hit::Source& s);
/// Instance `instance` has bits of that draw / of that mesh draw's cards (their threshold, and whether they are outline-only): true when it has an exact record
bool place_cut(uint32_t instance, uint64_t key);
/// The instance store's row that had a record has none now (vk_rt_inst.h)
void clear(uint32_t instance);
bool place_card(uint32_t instance, uint64_t key, float threshold, bool outline);
/// A terrain patch's (vk_rt_holes.h) record for the exact test: its map's handle, the matrix from the world's (x, z) to the map, the triangles; noted each frame the patch is placed, and
/// placed on the instance that has its bits (hit::place). RX_VK_RT_ALPHA_CTL's holes=0|1 is read by holes_on()
void note_holes(uint64_t key, const float m[6], float threshold, uint32_t map_handle, uint32_t prims);
bool place_holes(uint32_t instance, uint64_t key);
bool holes_on();
/// The records and the header written, recorded into cmd after the top level's records (hit::flush); the status line every 600 frames
void flush(VkCommandBuffer cmd, uint32_t instances);

/// Whether a cut-out's alpha reference is read as the game reads it (RX_VK_RT_ALPHA_FADE, default 1; the control file's fade=0|1: live), whether or not the exact test is built: vk_rt_fade.h
bool fade_rule();
/// Whether a cut-out the game fades out by a term of its program is read by it (RX_VK_RT_ALPHA_FADEOUT, default 0; the control file's fadeout=0|1: live): vk_rt_fadeout.h
bool fadeout_rule();

/// The distance (metres) within which the receiver of a sun ray is near the camera: a blocker only the static shadow map draws is passed over then (0: the rule is off, or the EXACT builds are
/// not used: the blockers count everywhere, as #727 has them). RX_VK_RT_BLOCKER_NEAR (default 50), the control file's blockernear=
float blocker_near();
/// What a pass binds: the records' buffer (VK_NULL_HANDLE before the first flush), and the table's set as set 1 of the pipeline's layout
VkBuffer table();
void bind_textures(VkCommandBuffer cmd, VkPipelineLayout layout);
/// The set layout the pass's pipeline layout takes as its set 1
VkDescriptorSetLayout texture_layout();
/// The passes' EXACT builds (shaders/rt_alpha_exact_build.sh); null when variants() is false
const uint32_t* ao_shader(size_t* words);
/// (the same without the exact test: the blocker rule only)
const uint32_t* ao_shader_plain(size_t* words);
const uint32_t* gi_shader(bool fetch, size_t* words);

}   // namespace mkwvk::rt::alphax
