// (longshot) Script mods' screen effects in the renderer (longshot/gfx's gfx.effect; the Modding API spec's 10.3): each
// effect a mod made is its own GLSL fragment shader, compiled by the mod's tools with the pinned glslang (longshot-mod
// shaders), checked against the template by the game side and again here (fx_spirv.h), and drawn as a full-screen pass over
// the picture at its point of the gameplay upscale. The game side lists them as GAME_PASS_SHADER passes of game_post_passes
// (game/game.h, MkwVkHost version 55; fx_list.h takes them) and hears back what became of each (game_post_report). The rules
// are docs/dev/reference/architecture.md#screen-effects, the template for authors assets/modding/docs/gfx.md.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "mod_gfx.h"
#include "vk_internal.h"

namespace mkwvk {

struct Texture;

/// Once a present (vk_replay.cpp, beside temporal_idle): the game side's list taken again when it changed (its new shaders
/// checked and their pipelines made), the effects' GPU times read back and judged against the budget, and what became of
/// each told to the game side. With no mod's effect ever listed: one call of game_post_passes, and its generation compared
void fx_poll();
/// Whether any effect is on (a relaxed load): the dispatch path asks only this before anything else of the effects
bool fx_any();
/// The effects of `point` (MKWVK_FX_BEFORE_UPSCALE: on the gameplay upscale's input, its square-root encoded scene;
/// MKWVK_FX_AFTER_UPSCALE: on its output, the picture, then those of MKWVK_FX_BEFORE_HUD) recorded over `target` (level 0,
/// one layer, B10G11R11 or RGBA16F, sampled and stored into), outside a pass. view_format: the format the upscale reads the
/// target in (an input kept as RGB9E5 bits is not written back: unsupported there). True: it recorded commands (pipelines,
/// descriptors and viewport bound are not the caller's any more)
bool fx_run(VkCommandBuffer cmd, int point, Texture* target, VkFormat view_format);

/// One of a mod's effects, for its page in the Mods tab (vk_menu.cpp)
struct FxSummary {
    uint64_t id = 0;
    int point = 0;              // (MKWVK_FX_*)
    bool on = false;            // (the mod's switch: Effect.setEnabled)
    bool player_on = true;      // (the player's switch, fx_player_set)
    int state = MKWVK_FX_WAITING;
    double gpu_ms = 0;          // (its GPU time a frame, averaged; 0 not measured)
    std::string why;            // (why it is stopped or not drawn, "" none)
};
/// The effects the mod of that id has now, in the order they run (the menu's thread)
std::vector<FxSummary> fx_effects_of(const char* mod);
/// The player's switch of effect `id` (the Mods tab, a mod's page): off, it is not drawn, and the mod's Effect.info() says
/// it is not running. For the session: an effect made again is on
void fx_player_set(uint64_t id, bool on);

} // namespace mkwvk
