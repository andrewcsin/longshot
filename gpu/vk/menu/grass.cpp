// The Insert menu's Grass distance (#1382): held at the game's reach until the larger lists are safe.
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
/// Grass distance is held at the game's reach while the larger lists are disabled.
const char* tx_grass_distance(int v) {
    static const char* t[] = {"Game's"};
    return (unsigned)v < 1 ? t[v] : t[0];
}
} // namespace

MENU_MODULE(grass) {
    menu::tab("graphics")
        .section("detail")
        .row({.key = "grass_distance",
              .label = "Grass distance",
              .help = "The game's grass distance is used while larger grass lists are unavailable.",
              .value = &opts.grass_distance,
              .lo = 0, .hi = 0,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_grass_distance(v)); }}, menu::after("anisotropic_filtering"));
}

} // namespace mkwvk
