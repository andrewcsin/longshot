// (longshot) The ray-tracing geometry probe (vk_rt_probe.cpp, rt_probe_policy.h): RX_VK_RT_PROBE=<every> reads one frame in
// every that many back, mesh draw by mesh draw, through the mesh fallback's records, and logs what a ray tracer would get of
// the world: the triangles each draw makes, whether they unproject to finite world points, and which draws stand still between
// probe frames. A diagnostic: nothing of it runs unless the switch is set.
#pragma once

#include <cstdint>
#include <cstdlib>

#include "vk_internal.h"

namespace mkwvk {

/// A mesh draw as the probe sees it (vk_draw.cpp, after the fallback's dispatches, before the draw's pass)
struct RtProbeDraw {
    uint64_t key = 0;                       // the program
    bool fallback = false;                  // its task and mesh stages ran as compute dispatches, their records below
    bool task = false, indirect = false;
    int groups = 0;                         // the draw's mesh (or task) workgroups
    uint32_t width = 0, height = 0;         // the targets
    int colours = 0;                        // colour targets (0: depth only)
    bool depth = false;
    int colour_format = 0;                  // VkFormat of the first colour target
    VkBuffer records = VK_NULL_HANDLE;      // the fallback's records this draw filled (VK_NULL_HANDLE: a native mesh draw)
    uint64_t records_bytes = 0;
    uint32_t record_words = 1, corners = 3; // rt_probe::Layout
    uint32_t position_lines = 0xFFFFFFFFu;  // Program::fallback_position_lines
    uint64_t cameras[8]{};                  // uniform buffers that may hold the camera block, in the order to try
    int n_cameras = 0;
};

/// RX_VK_RT_PROBE is set to a frame count (read once)
inline bool rt_probe_on() {
    static const bool on = [] {
        const char* e = getenv("RX_VK_RT_PROBE");
        return e && atoi(e) > 0;
    }();
    return on;
}
/// This frame is one the probe reads back (rt_probe::probe_frame)
bool rt_probe_frame();
/// A mesh draw on a probe frame: its records copied for the CPU (a native mesh draw is only counted)
void rt_probe_mesh_draw(VkCommandBuffer cmd, const RtProbeDraw& d);
/// Once a frame, on the presentation thread (do_present): the probe frames whose copies the GPU has finished are read and logged
void rt_probe_tick();

}   // namespace mkwvk
