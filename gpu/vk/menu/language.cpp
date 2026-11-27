// The Insert menu's language rows (#1633), on the Gameplay tab: the game's language (language.txt, written when the row is
// left: vk_menu.cpp game_lang_tick) and this menu's.
#include "menu_module.h"

#include "vk_menu_i18n.h"
#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#endif

namespace mkwvk {

namespace {
} // namespace


#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(language_rows, "menu_language") {
    take_setting(opts.menu_lang, now.menu_language, 0, i18n::lang_count());
}
#endif

} // namespace mkwvk
