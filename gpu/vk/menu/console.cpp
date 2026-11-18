// The Insert menu's rows for the Debug tools console (#1641; vk_console.cpp draws it, console_ui.h is its model), in the Debug
// tab's Developer section right after Save my pipeline list, shown with Debug tools on (menu_cheats_on: the Debug tools row or
// HOS_OOT_CHEATS=1). Console opens it, for a controller, which has no ` key (menu_open_console: the menu closes, the console
// opens at the next tick); Console height and Notify time change at once, are saved as con_height and con_notifytime and are
// exempt from the Quality preset.
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_con_height(int v) {
    static const char* const names[] = {"Third", "Half", "Full"};
    return names[v >= 0 && v < 3 ? v : 1];
}
const char* tx_con_notify(int v) {
    static const char* const names[] = {"Off", "3 s", "5 s", "8 s"};
    return names[v >= 0 && v < 4 ? v : 2];
}
} // namespace

MENU_MODULE(console) {
    menu::tab("debug")
        .row({.key = "console",
              .label = "Console",
              .help = "A console that drops from the top of the screen: type a command (help lists them) and read its answer. The key "
                      "above Tab opens and closes it too, while Debug tools is on. Esc or B closes it.",
              .kind = menu::Kind::Action,
              .choices = {"Open"},   // (its cell's text)
              .shown = MENU_HOOK(menu_cheats_on),
              .text = [](int) { return std::string("Open"); },
              .on_activate = MENU_HOOK(menu_open_console)}, menu::after("save_pipeline_list").order(1))
        .row({.key = "con_height",
              .label = "Console height",
              .help = "How much of the picture the console covers when it is open: a third, a half or all of it. Changes at once.",
              .value = &opts.con_height,
              .lo = 0, .hi = 2,
              .preset_exempt = true,
              .shown = MENU_HOOK(menu_cheats_on),
              .text = [](int v) { return std::string(tx_con_height(v)); }}, menu::after("save_pipeline_list").order(2))
        .row({.key = "con_notifytime",
              .label = "Notify time",
              .help = "How long the console's last lines stay at the top of the picture with the console closed. Off shows none. "
                      "Changes at once.",
              .value = &opts.con_notifytime,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .shown = MENU_HOOK(menu_cheats_on),
              .text = [](int v) { return std::string(tx_con_notify(v)); }}, menu::after("save_pipeline_list").order(3));
}

} // namespace mkwvk
