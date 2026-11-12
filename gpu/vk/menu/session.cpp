// The Insert menu's Restart and Quit (#1633): the Gameplay tab's last rows, after Bug report. Each asks for a second press
// (Setting.confirm: "Press again to confirm"; Esc or B cancels), then the menu saves its options and the pipeline cache, as
// the window's own close does not force the cache, and the game starts again or closes (menu_restart_game, menu_quit_game:
// vk_menu.cpp's, menu_module.h). Restart in place, the row before them (after Skip title screen), makes Restart's second press
// ask the game to save where Link stands first and come back to that save (vk_menu.cpp's place_state, host/oot_restart.c).
#include "menu_module.h"

namespace mkwvk {

MENU_MODULE(session) {
    menu::tab("gameplay")
        .row({.key = "restart_in_place",
              .label = "Restart in place",
              .help = "On: Restart has the game save where you stand first, by its own autosave, then starts it again and loads that "
                      "save, so you are back at the same spot. What the game's save does not hold starts afresh: enemies, things in "
                      "flight, a conversation. Where the game takes no save (a cutscene, a talk, a loading screen), Restart says so "
                      "and asks again before it goes to the title. Off: Restart always goes to the title.",
              .kind = menu::Kind::Toggle,
              .value = &opts.restart_in_place,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::before("bug_report").order(350))
        .row({.key = "restart",
              .label = "Restart",
              .help = "Starts the game again. With Restart in place on, the game saves where you stand first and you come back there; "
                      "otherwise save your progress first. Press Enter or A twice to restart. Esc or B cancels.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(menu_restart_game),
              .confirm = true}, menu::after("bug_report").order(10))
        .row({.key = "quit",
              .label = "Quit",
              .help = "Save your progress first. Press Enter or A twice to quit. Esc or B cancels.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(menu_quit_game),
              .confirm = true}, menu::after("bug_report").order(20));
}

} // namespace mkwvk
