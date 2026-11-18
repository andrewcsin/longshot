// The reflection buffer (vk_rt_refl_buf.cpp, rt_refl_buf_policy.h, docs/ray-tracing.md, Reflection buffer): RX_VK_RT_REFL_WAY=buffer. Ours, not #727's. The lit programs' specular lookup stores a request
// (rt_refl_buf_policy.h) instead of tracing a ray; one compute pass at the start of the next frame traces the requests; the lookup reads the buffer that made. vk_rt_refl.cpp calls into this at the
// marked lines (refl_patch_fragment, refl_set_layout, refl_bind_set, refl_before_draw): the program, its set and the frame's block are #727's, the lookup and the pass are ours.
#pragma once

#include "vk_rt.h"

namespace mkwvk::rt::reflbuf {

/// RX_VK_RT_REFL_WAY=buffer, and the reflections' bit. Read once
bool wanted();
/// (ours) The reflection debug view asked for now (the path-traced control file's view=reflection | reflhit): 0 none, 1 the radiance the trace returned, 2 the hit's parts
int view_mode();
/// (ours) Draws it over the scene's colour (vk_rt_refl.cpp's debug hook, after the bloom's first target): true when it drew
bool show_view(VkCommandBuffer cmd, VkImageView scene, uint32_t width, uint32_t height);
/// (ours) On a sampled frame, at the same moment: the lit picture against the buffer's radiance over the pixels that hold a request, into the counters (the status line says the weight). Never draws
void measure_weight(VkCommandBuffer cmd, VkImageView scene, uint32_t width, uint32_t height);
/// (ours) Whether this is a sampled (counted) frame
bool sampling_now();

/// What vk_rt_refl.cpp's frame holds, handed over at the end of refl_before_draw (it holds its own lock: nothing here may call back into it)
struct Frame {
    bool prepared = false;            // (this frame's block and top level are made: a lit draw into the scene's colour has been through prepare())
    bool into_scene = false;          // (this draw goes into the scene's colour of the frame, prepared)
    bool kept = false;                // (the frame before's lit picture is kept and usable)
    VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
    VkBuffer block = VK_NULL_HANDLE;  // (#727's frame block, rt_refl_lookup.frag's ReflFrame: this frame's slot is block_offset; slot 0 is "off")
    uint32_t block_offset = 0, block_range = 0;
    VkImageView kept_color = VK_NULL_HANDLE, kept_depth = VK_NULL_HANDLE;   // (the frame before's lit picture with its levels, and its depth as a distance)
    VkBuffer materials = VK_NULL_HANDLE, alpha_table = VK_NULL_HANDLE, alpha_bits = VK_NULL_HANDLE;
};

/// rt_refl_spirv::patch with our lookup (the same linker, the set number a program's reflection set has: 2 after global illumination's, else 1); returns that set, 0: left alone
uint32_t patch_fragment(std::vector<uint32_t>& spirv, bool after_gi);
/// The lit programs' set of ours
VkDescriptorSetLayout set_layout();
/// At the end of refl_before_draw, for every draw: the frame's work (the pass, the clears, the blocks) at the first lit draw into the scene, and this draw's class
void after_draw(VkCommandBuffer cmd, const NvnState& s, const Program& p, const DrawTargets& at, const Frame& f);
/// After a lit draw's own descriptors are bound (refl_bind_set's place): the real set for a draw into the scene of a prepared frame, else the "off" set
void bind_set(VkCommandBuffer cmd, const Program& p, const DrawTargets& at);

}  // namespace mkwvk::rt::reflbuf
