// The Insert menu's Detail rows (#1633): the Graphics tab's Detail section, after HDR: how sharp textures stay at a slant
// (anisotropic filtering, its samplers made again on a change by set_row). (Grass distance, after it, is the grass system
// mod's setting, and Shadow resolution, after that, the shadows system mod's: game/mods/grass and game/mods/shadows,
// drawn by game_rows.cpp.)
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
/// Anisotropic filtering: the game's own, or 2x to 16x (vk_draw.cpp aniso_override)
const char* tx_anisotropy(int v) {
    static const char* t[] = {"Game's", "2x", "4x", "8x", "16x"};
    return (unsigned)v < 5 ? t[v] : t[4];
}
} // namespace

MENU_MODULE(detail) {
    menu::tab("graphics")
        .heading("detail", "Detail", menu::after("hdr"))
        .row({.key = "anisotropic_filtering",
              .label = "Anisotropic filtering",
              .help = "Keeps textures sharp on surfaces seen at a slant, such as the ground ahead: higher is sharper in the distance, for a "
                      "little GPU time. Game's is the console's own (1x or 2x).",
              .value = &opts.anisotropy,
              .lo = 0, .hi = 4,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_anisotropy(v)); }});
}

} // namespace mkwvk
