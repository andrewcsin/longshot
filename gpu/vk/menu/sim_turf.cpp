// The Graphics tab's link to the Simulated turf page (sim_turf_settings). The page's rows are the grass system mod's
// settings (game/mods/grass: each area's preset, the global multipliers, the turf resource's edits), drawn by
// game_rows.cpp in this page; the renderer keeps the link and the turf's private lists, which measure the demand those
// settings make and resize on their own (vk_draw.cpp sim_turf_private_binding).
#include "menu_module.h"

namespace mkwvk {
namespace {
constexpr char sim_turf_about[] =
    "Simulated turf is the broad field grass animated by the game's fluid simulation: the dense carpet that bends and "
    "ripples around Link. Grass distance controls separate short decorative blades.";
} // namespace

// (after Anisotropic filtering: the renderer's own list holds no mod's row to follow; the menu mod's layout puts it
// after Grass distance, game/mods/menu/src/layout.ts)
MENU_MODULE(sim_turf) {
    menu::tab("graphics")
        .row({.key = "@Simulated turf",
              .label = "Simulated turf",
              .help = sim_turf_about,
              .kind = menu::Kind::Page,
              .opens = "sim_turf_settings"}, menu::after("anisotropic_filtering"));
}

} // namespace mkwvk
