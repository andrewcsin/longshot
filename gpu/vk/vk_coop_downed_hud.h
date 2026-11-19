// Down but not out's HUD (host/oot_coop_downed_hud.h, docs/coop.md): the host's word of what this player sees of it, and the drawing of it over the game's image.
#pragma once
#include <cstdint>
#include "vk_api.h"
namespace mkwvk {
namespace ui { struct Ctx; }
// One read a frame: false (and a zeroed *out) when nothing is to be drawn. The host's callback is one atomic read while the rule is off.
bool coop_downed_hud_read(MkwVkCoopDownedHud& out);
void coop_downed_hud_draw(ui::Ctx& c, const MkwVkCoopDownedHud& hud);
}
