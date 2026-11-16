// A terrain patch open where the game's map says hole (RX_VK_RT_TERRAIN_HOLES=0|1, default 1; RX_VK_RT_ALPHA_CTL's holes=0|1 live; with RX_VK_RT_ALPHA=1, on a device with no
// opacity micromaps: #727's own path makes micromaps from the same map, vk_rt_scene.cpp's holes_note). The game discards the ground where its map has a hole (rt_terrain_holes_math.h):
// a village's own ground lies below the height field there. The top level's patch was the whole grid, so it lay over the village as a sheet and shadowed it from the sun.
//
// A patch is a bottom level of our own (rt_scene_terrain.comp writes its vertices, world positions, into the frame's arena when what places them changed). When it is built, the scene
// part calls patch(): a range of the bits arena (vk_rt_hit.h's region_for) for the patch's triangles, and a job that, once the vertices are written (bake(), recorded right after),
// sets each micro-triangle's bit where the map is not a hole at any of four places in it (shaders/rt_terrain_holes.comp). An instance of the patch with such a range is placed like a cut-out
// (not opaque: the candidate loop tests the bits), and with an exact record (vk_rt_alphax.h's note_holes) the sun's, the AO's and the GI's rays look at the map's texel at the candidate's own
// place. A patch not built this frame has its bits as they were (keep()). Copies of a patch (the camera's, the cascades', the static shadow map's) are the scene's instances of its notes, each
// with its own key.
#pragma once

#include "vk_rt.h"
#include "vk_rt_hit.h"

namespace mkwvk::rt::holes {

/// What a patch's note says of its hole map (vk_rt_scene.cpp's Cut as holes_note made it)
struct Map {
    float m[6]{};            // (the world's (x, z) to the map's coordinate)
    float threshold = 0.5f;
    uint32_t handle = 0;     // (the map texture's handle: the low 20 bits name it)
};

/// RX_VK_RT_TERRAIN_HOLES with RX_VK_RT_ALPHA: patches get hole bits (read once)
bool wanted();
/// The live switch (holes=0|1) is on: the bits are placed. Off: every patch is placed whole, solid, as before
bool placed_now();

/// A patch built this frame (key: the scene's, one for each bottom level of a patch; vertices: device address of its world positions, three floats each, `vertex_count` of them; indices: of
/// its triangle list, three 32-bit indices each): its range in the arena and the job that bakes it. Level 0 (and the reason in the status line) when it has none
hit::Region patch(uint64_t key, const Map& map, uint32_t prims, uint32_t vertex_count, uint64_t vertices, uint64_t indices, uint64_t frame);
/// A patch built before and not moved: its range, as it was (level 0: it had none, or the live switch is off)
hit::Region keep(uint64_t key, uint64_t frame);
/// The frame's bakes, recorded into cmd outside a render pass, after the patches' vertices were written
void bake(VkCommandBuffer cmd);
/// A terrain note had no hole map (no discard in the pre-pass stage, or its words were not readable): counted for the status line
void note_none();

}   // namespace mkwvk::rt::holes
