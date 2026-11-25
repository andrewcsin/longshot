// The Insert menu's Menu drawn by mods, in the Debug tab's Developer section: the menu's body drawn by the mods' UI, the menu
// system mod's tree (game/mods/menu, TypeScript: its tabs and rows from the renderer's declarations) with the Mods tab system
// mod's (game/mods/mods-tab) in its Mods tab, instead of the menu's own drawing, so the two can be compared in the game before
// the old one goes; the engine's fallback rows (engine:menu-fallback) when a menu mod did not start. On by default (off: the
// menu's own drawing, a way back for one step, until that drawing goes); it takes
// effect at once (vk_menu.cpp menu_hosted, menu_host_draw, menu_host_tick; docs/dev/reference/settings-declarations.md).
#include "menu_module.h"

namespace mkwvk {

MENU_MODULE(mod_ui_menu) {
    menu::tab("debug")
        .row({.key = "menu_mod_ui",
              .label = "Menu drawn by mods",
              .help = "Draws the menu's tabs and rows with the menu's and the Mods tab's system mods, through the mods' UI, "
                      "instead of the menu's own drawing: the same settings, to compare the two. This row is in that drawing's "
                      "Debug tab too.",
              .kind = menu::Kind::Toggle,
              .value = &opts.menu_mod_ui,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::after("save_pipeline_list").order(110));
}

} // namespace mkwvk
