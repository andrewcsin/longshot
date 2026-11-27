// The languages (#1633, #2434 f): the game's (language.txt, the host's at the next start) and the Insert menu's, both the
// game's settings (game/mods/interface: game_language, menu_language), taken from its snapshot here.
#include "menu_module.h"

#include "vk_menu_i18n.h"
#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#include "vk_internal.h"   // (logf)
#endif

namespace mkwvk {

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: the menu's language from the game's snapshot: the renderer reads it where it draws)
MENU_SETTINGS(language_rows, "menu_language") {
    take_setting(opts.menu_lang, now.menu_language, 0, i18n::lang_count());
}
// (#2434 f) The game's language: its setting's 0 is Auto (language.txt left as it is: the host's HOS_LANGUAGE, else
// language.txt's, else en-US), k the k-th of the game's languages (i18n's k - 1). The start pass takes language.txt's as the
// setting's when the two differ (the file was edited, or another build wrote it); a change is written to language.txt, the
// host's at the next start, and one that cannot be written goes back to language.txt's
MENU_SETTINGS(game_language, "game_language") {
    const int saved = i18n::game_lang_index() + 1;   // (language.txt's, as the setting counts)
    const int v = std::clamp(now.game_language, 0, i18n::game_lang_count());
    if (menu::starting()) {
        opts.game_lang = saved - 1;
        if (v != 0 && v != saved) hand_line("game_language", saved);
        return;
    }
    if (v == 0 || v == saved) return;
    if (i18n::set_game_language(v - 1)) {
        opts.game_lang = v - 1;
        return;
    }
    logf("menu: language.txt could not be written: the game language stays %s", i18n::game_lang_code(saved - 1));
    hand_line("game_language", saved);
}
#endif

} // namespace mkwvk
