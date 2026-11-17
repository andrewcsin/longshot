// The path-traced mode's denoiser plug-in (vk_rt_nrd.cpp, rt_nrd_policy.h, rt_nrd_shim.h, shaders/rt_nrd_front.comp, rt_nrd_back.comp, docs/ray-tracing.md, Path-traced mode, the plug-in). Ours, not #727's.
// denoise=2 (RX_VK_RT_PT_CTL, RX_VK_RT_PT_DENOISE) in the path mode runs a production denoiser from a DLL that is not part of the game (RX_VK_RT_NRD_DLL, else longshot_nrd.dll beside the game's module): the
// DLL describes the denoiser's compute shaders and images and hands out each frame's dispatches, this module makes the Vulkan objects and records them. Without the DLL, or when it fails, the mode's own denoiser
// (denoise=1) runs, with a line in the log.
#pragma once

#include <cstdint>
#include <string>

#include "vk_internal.h"

namespace mkwvk::rt::nrd {

/// What the trace pass gives a frame's run
struct Inputs {
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    uint64_t frame = 0;                      // (texture_frame_no())
    uint32_t width = 0, height = 0;          // (the size of the signals and of the plug-in's images: the scene's, or a scale of it)
    uint32_t full_width = 0, full_height = 0;   // (the scene's size; 0: the same as width and height)
    bool sun_plane = false;                  // (the sun's direct light is in plane 0 of the trace pass's image, outside the signals: the back pass adds it)
    int scale = 1;                           // (the signals' scale a side against the scene's: one sample for each block of scale x scale pixels)
    int offset[2]{0, 0};                     // (the sample pixel's place in its block)
    float sample_jitter[2]{0.0f, 0.0f};      // (where the sample sits against its scaled pixel's centre, in scaled pixels, x right and y down: told to the plug-in as part of the jitter)
    VkImageView depth = VK_NULL_HANDLE, guide_normal = VK_NULL_HANDLE, guide_albedo = VK_NULL_HANDLE, guide_specular = VK_NULL_HANDLE;   // (sampled)
    VkImageView accum = VK_NULL_HANDLE, scene = VK_NULL_HANDLE;   // (stored: the trace pass's image, the scene's colour)
    uint32_t stamp_plane = 1;                // (the plane of this frame's surface stamps in the trace pass's image)
    bool restart = false;                    // (no history at all this frame)
    int view = 0;                            // (the trace pass's view number)
    const float* view_mat = nullptr;         // (the game's camera: world to view, row major; the projection, row major, OpenGL's depth, the jitter in its third column; the clip to the world; the eye; the jitter in clip space)
    const float* proj = nullptr;
    const float* inv_view_proj = nullptr;
    const float* eye = nullptr;
    const float* jitter = nullptr;
};

/// A word of RX_VK_RT_PT_CTL (rt_nrd_policy.h Params): true when it was one of the plug-in's
bool word(const char* w);
/// The plug-in found, loaded and its objects made for this size (made once, again when the size changes; false once it failed or is not there: said in the log, the caller falls back). Outside a render pass
bool prepare(VkCommandBuffer cmd, uint32_t width, uint32_t height);
/// The frame's passes recorded (the front pass, the plug-in's dispatches, the back pass); false: nothing was recorded, and the plug-in is not tried again (said in the log)
bool run(const Inputs& in);
/// Once a frame, at its first run of the pass: images that were let go are freed after their frames, and a plug-in that has been of no use for 300 frames is let go (`in_use`: it ran, or is wanted)
void tick(uint64_t frame, bool in_use);
/// All of its images and pipelines let go (kept: the DLL)
void release();
/// How many times `nrdretry=1` has acted (the caller says a refusal again when it changes)
uint32_t retries();
/// Whether `denoise=2` has failed or is not there (the mode's own denoiser has taken its place)
bool failed();
/// For the status line: the images it made and freed, what it holds and what waits to be freed; its text (empty when it has nothing)
struct Stats {
    uint32_t made = 0, freed = 0, pending = 0;
    uint64_t bytes_live = 0, bytes_pending = 0;
    bool active = false;
};
Stats stats();
std::string status_text();

}  // namespace mkwvk::rt::nrd
