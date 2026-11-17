// The Insert menu's Link's colours row (#1616), on the Gameplay tab after Skip opening: the colour of Link's tunic and cap, -1 the
// game's own, else 0xRRGGBB. The row is a page, not a number to step: Enter, A or a click opens it (menu_open_link_colours: the page,
// look_picker.h's picker, and its state are vk_menu.cpp's draw_look and menu_tick); the colour's chip and arrow are drawn by
// vk_menu.cpp's value cell. longshot_options.ini keeps it as link_tunic=RRGGBB or off, and HOS_LINK_TUNIC sets it for a run (both
// are vk_menu.cpp's, as the row's value is not a step). Fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#include "menu/link_colours.h"
#include "look_picker.h"

#include <string>

namespace mkwvk {

const char* tx_link_tunic(int v) {
    static thread_local char t[8];   // (the menu's drawing and the control bridge's thread both ask)
    if (v < 0) return "Game's own";
    look_picker::format_hex(v, t);
    return t;
}

MENU_MODULE(link_colours) {
    menu::tab("gameplay")
        .row({.key = "link_tunic",
              .label = "Link's colours",
              .help = "The colour of Link's tunic and cap: pick a preset, mix one with the picker, or type its hex code. Opens its page.",
              .kind = menu::Kind::Action,
              .value = &opts.link_tunic,
              .lo = -1, .hi = 0xFFFFFF,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_link_tunic(v)); },
              .on_activate = MENU_HOOK(menu_open_link_colours)}, menu::after("skip_opening"));
}

} // namespace mkwvk
