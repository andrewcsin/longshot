// The Insert menu's languages (vk_menu_i18n.cpp): the Menu language row's list, the game's language, and the language's code
// the menu system mod looks its translations up in (game/mods/menu/strings/, longshot/i18n). The renderer's texts are
// English: tr gives a text as it is (ui::text and the others, vk_ui_theme.h, still call it).
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace mkwvk::i18n {

/// The language now: an index into the menu's languages (0 English)
int lang_now();
/// Its code ("pt-BR", "ja", "en")
const char* lang_code();
/// The plural form a count takes in it: 0 one, 1 more than one, 2 many (Russian and Polish only: 5 and up, 11 to 14, ...)
int plural(int n);
/// The Menu language row's choices: 0 Auto, then each of the menu's languages by its own name
int lang_count();
const char* lang_name(int index);
/// The language the game runs in, e.g. "pt-BR", read once as host/nn_applet.c reads it: HOS_LANGUAGE over language.txt (its
/// first line that is not blank or a comment and names a language the game has), any case, "en-US" when neither does. The
/// menu's Auto follows it until the next start
const std::string& game_language();

/// The game's languages, as longshot-builder LANGUAGES lists them (language.txt's codes), each by its own name
int game_lang_count();
const char* game_lang_code(int index);
const char* game_lang_name(int index);
/// The index of language.txt's language as last saved (the game's next start; the one it runs in until a change), 0 (English
/// (US)) when it is none of them
int game_lang_index();
/// language.txt's code line set to that language (its comments kept): the game reads it at its next start. False when the
/// file could not be written (it is then as it was). The menu's Auto stays on game_language() until the restart
bool set_game_language(int index);
/// The languages' names the Game language and Menu language rows showed (game_lang_name, lang_name) since the last call, as
/// {code, name}: those with letters past Latin (Русский, 日本語, 한국어, 简体中文 ...), each once. vk_paint.cpp merges in a font
/// of their letters when the menu's fonts lack them, whatever language the menu is in
std::vector<std::pair<std::string, std::string>> names_shown_since();

/// A text as the renderer draws it: s itself (the translations are the menu system mod's)
const char* tr(const char* s);
/// What the renderer draws itself in the menu's language (the start-up screen, the FPS counter, the frame's prompts): the
/// engine's own strings, game/strings/<lang>.json, through MkwVkHost.engine_text (defined in vk_menu.cpp); the English
/// itself with no host or no such text. The string stays valid for the run
const char* engine(const char* english);
std::string tr_text(const std::string& s);

}  // namespace mkwvk::i18n
