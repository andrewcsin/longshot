// The Insert menu's rows for the user interface and HUD display options, on the Interface tab.
#include "menu_module.h"

#include <string>

#include "vk_api.h"

namespace mkwvk {

namespace {
const char* tx_hud_mode(int v) { return v ? "Toggle with L3" : "Always visible"; }
MODULE_HINTS(hn_hud_mode, 0, "The element remains permanently on screen during gameplay.",
             "The element is hidden during gameplay and toggles visibility when pressing L3.")
} // namespace

int menu_interface_option(int id) {
    switch (id) {
    case HOS_OPT_HUD_HEALTH_MODE: return opts.hud_health_mode;
    case HOS_OPT_HUD_EQUIP_MODE: return opts.hud_equip_mode;
    case HOS_OPT_HUD_MINIMAP_MODE: return opts.hud_minimap_mode;
    case HOS_OPT_HUD_ITEMS_MODE: return opts.hud_items_mode;
    default: return 1;
    }
}

MENU_MODULE(interface) {
    menu::tab("interface")
        .row({.key = "hud_health_mode",
              .label = "Hearts and magic",
              .help = "Whether the heart containers and magic meter are always visible or toggled with L3.",
              .value = &opts.hud_health_mode,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_hud_mode(v)); },
              .hint = hn_hud_mode}, menu::first().order(100))
        .row({.key = "hud_equip_mode",
              .label = "D-pad equipment",
              .help = "Whether the D-pad item and equipment switcher is always visible or toggled with L3.",
              .value = &opts.hud_equip_mode,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_hud_mode(v)); },
              .hint = hn_hud_mode}, menu::after("hud_health_mode").order(110))
        .row({.key = "hud_minimap_mode",
              .label = "Minimap",
              .help = "Whether the minimap in the lower-right corner is always visible or toggled with L3.",
              .value = &opts.hud_minimap_mode,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_hud_mode(v)); },
              .hint = hn_hud_mode}, menu::after("hud_equip_mode").order(120))
        .row({.key = "hud_items_mode",
              .label = "Action and item buttons",
              .help = "Whether the item buttons and action prompt buttons are always visible or toggled with L3.",
              .value = &opts.hud_items_mode,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_hud_mode(v)); },
              .hint = hn_hud_mode}, menu::after("hud_minimap_mode").order(130));
}

} // namespace mkwvk
