// The Insert menu's Restart and Quit (#1633): the Gameplay tab's last rows, after Bug report. Each asks before it acts
// (Setting.confirm, its question: the ImGui menu's "Press again to confirm", the Settings mod's dialog; Esc or B cancels),
// then the menu saves its options and the pipeline cache, as the window's own close does not force the cache, and the game
// starts again or closes (menu_restart_game, menu_quit_game: vk_menu.cpp's, menu_module.h).
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_PRESS)
#endif

namespace mkwvk {

MENU_MODULE(session) {
    menu::tab("gameplay")
        .row({.key = "restart",
              .label = "Restart",
              .help = "Starts the game again. Save your progress first. Press Enter or A twice to restart. Esc or B cancels.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(menu_restart_game),
              .confirm = "Restart the game now? Unsaved progress is lost."}, menu::after("bug_report").order(10))
        .row({.key = "quit",
              .label = "Quit",
              .help = "Save your progress first. Press Enter or A twice to quit. Esc or B cancels.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(menu_quit_game),
              .confirm = "Quit the game now? Unsaved progress is lost."}, menu::after("bug_report").order(20));
}

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: its buttons by their keys, apart from the rows: the game's typed press)
MENU_PRESS(restart, "restart", true) { menu_restart_game(); }
MENU_PRESS(quit, "quit", true) { menu_quit_game(); }
#endif

} // namespace mkwvk
