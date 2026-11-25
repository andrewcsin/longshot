// The Insert menu's Autosave row, on the Debug tab under the Debug tools (the cheats system mod's rows, game/mods/cheats):
// it works with the tools off, and the tools turn it off as they are turned on (the cheats mod sets it). Its key in
// longshot_options.ini is as it was ("autosave:", tests/test_menu_ini_keys.py keeps it).
#include "menu_module.h"

namespace mkwvk {

MENU_MODULE(autosave) {
    menu::tab("debug")
        .row({.key = "autosave:",
              .label = "Autosave",
              .help = "Works with Debug tools off. Turning it off skips supported autosaves. You can still save manually.",
              .kind = menu::Kind::Toggle,
              .value = &opts.transition_autosave,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::first());
}

} // namespace mkwvk
