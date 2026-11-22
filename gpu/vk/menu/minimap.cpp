// The Insert menu's Minimap button row (host/oot_minimap.c), on the Controls tab after the camera's inversion: a button that
// shows or hides the minimap during gameplay. The shown or hidden choice the button saves is opts.minimap, the ini line
// minimap= (vk_menu.cpp save and menu_init, menu_option_set HOS_OPT_MINIMAP): it has no row, the button is how it is changed.
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_minimap_button(int v) { return v == 1 ? "D-pad down" : "Off"; }
} // namespace

MENU_MODULE(minimap) {
    menu::tab("controls")
        .row({.key = "minimap_button",
              .label = "Minimap button",
              .help = "A button that shows or hides the minimap during gameplay, whatever the In-Game Interface option does with "
                      "it: Pro can have a minimap and Normal can go without, and the rest of the interface stays. Hold it to "
                      "switch; a tap does what the game gives it (the boots), as the button does in menus and cutscenes. The "
                      "choice is kept. Off: the minimap as the game has it.",
              .value = &opts.minimap_button,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_minimap_button(v)); }}, menu::before("@Controls").order(175));
}

} // namespace mkwvk
