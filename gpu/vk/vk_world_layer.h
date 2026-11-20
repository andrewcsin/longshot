// (longshot) The mods' world layer in the renderer (longshot/gfx's gfx.world; the Modding API spec's 10.1): the shapes the host
// lists each frame (host/modapi/gfx_world.c, gpu/vk/mod_world.h; MkwVkHost version 37's world_take) drawn inside the scene on the
// gameplay upscale's picture, before the screen effects after it and the game's HUD, each fragment tested against the
// scene's own depth. The math is world_layer.h (tests/world_layer_test.cpp); the rules are
// docs/dev/reference/architecture.md#the-world-layer, the guide for authors docs/modding/world.md.
#pragma once

#include <cstdint>

#include "mod_world.h"
#include "vk_internal.h"

namespace mkwvk {

struct Texture;

/// Once a present (vk_replay.cpp do_present, beside fx_poll), on the thread that presents: the host's newest list taken when
/// there is one (the one held before given back). With no mod that ever drew in the world: one call of the host's world_take,
/// which is one relaxed load there
void world_layer_poll();
/// Whether the list held has anything to draw (a relaxed load): the dispatch path and the temporal chain ask only this
bool world_layer_any();
/// The gameplay upscale's picture written (vk_draw.cpp upscale_written, level 0, outside a pass): the list held drawn into it
/// with the scene the temporal chain took this frame (vk_temporal.h temporal_world_scene). True: it recorded commands
/// (pipelines, descriptors and the viewport bound are not the caller's any more)
bool world_layer_run(VkCommandBuffer cmd, Texture* picture);

} // namespace mkwvk
