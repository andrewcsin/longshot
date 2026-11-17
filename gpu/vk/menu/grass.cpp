// The Insert menu's Grass distance (#1382): the Graphics tab's Detail section, after Anisotropic filtering: how far the grass
// stays full, the short blades (Kokiri Forest's tufts, the moss on its stones) and Hyrule Field's grass. vk_draw.cpp changes
// the copy of the scene buffer the GPU reads (grass_reach, grass_words); RX_VK_GRASS_DISTANCE over the row for a run.
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
/// Grass distance: the game's reach for the grass, or 2x to 4x (vk_draw.cpp grass_reach)
const char* tx_grass_distance(int v) {
    static const char* t[] = {"Game's", "2x", "3x", "4x"};
    return (unsigned)v < 4 ? t[v] : t[0];
}
} // namespace

MENU_MODULE(grass) {
    menu::tab("graphics")
        .section("detail")
        .row({.key = "grass_distance",
              .label = "Grass distance",
              .help = "How far away the grass stays full. The short blades, such as Kokiri Forest's tufts and the moss on its stones, the game "
                      "stops at about 20 m; Hyrule Field's grass it thins out from 8 m. Higher keeps both further out, for some GPU time. The "
                      "short blades change at once, the field's grass as you move on or the area loads again.",
              .value = &opts.grass_distance,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_grass_distance(v)); }}, menu::after("anisotropic_filtering"));
}

} // namespace mkwvk
