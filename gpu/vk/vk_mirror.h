// (longshot) Mirror Mode (vk_mirror.cpp): the world mirrored left to right, as a mirrored second quest is, the HUD and the
// menus as they are. The Insert menu's Gameplay → Mirror mode row (opts.mirror_mode; the game side reads it as
// HOS_OPT_MIRROR, host/nn_hid.c and host/mouse_native.c, to mirror the sticks and the mouse camera).
#pragma once

#include "vk_internal.h"

namespace mkwvk {

struct Texture;
/// The gameplay upscale's picture (its output, at level), just written by whoever upscaled the scene (the game's network,
/// a stand-in for DLSS / FSR, the fallback), before the game draws its HUD into it: mirrored in place when Mirror mode is
/// on. Anything else (off, null, a level, another format or shape, a format without blits) is left alone. Called before
/// framegen_hud_before, so frame generation's copy is of the mirrored picture.
void mirror_picture(VkCommandBuffer cmd, Texture* picture, uint32_t level);
/// Whether Mirror mode is on (the row): what vk_draw.cpp asks before finding the picture
bool mirror_on();

} // namespace mkwvk
