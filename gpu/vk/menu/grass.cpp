// Grass distance from #1382, in the current modular Insert menu. The uniform changes apply immediately; the renderer's
// private grass lists measure their resulting demand and resize independently (vk_draw.cpp grass_private_binding).
#include "menu_module.h"

#include <string>

namespace mkwvk {
namespace {
const char* tx_grass_distance(int v) {
    static const char* names[] = {"Game's", "2x", "3x", "4x"};
    return (unsigned)v < std::size(names) ? names[v] : names[0];
}
} // namespace

MENU_MODULE(grass) {
    menu::tab("graphics")
        .row({.key = "grass_distance",
              .label = "Grass distance",
              .help = "How far away grass stays full. The short blades, such as Kokiri Forest's tufts and moss, stop at about 20 m in "
                      "the game; Hyrule Field's grass thins from 8 m. Higher keeps both farther out and adaptively gives saturated "
                      "grass lists more room, for GPU time and video memory. Applies at once.",
              .value = &opts.grass_distance,
              .lo = 0, .hi = 3,
              .text = [](int v) { return std::string(tx_grass_distance(v)); }},
             menu::after("anisotropic_filtering"));
}

} // namespace mkwvk
