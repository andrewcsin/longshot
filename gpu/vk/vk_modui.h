// (longshot) Script mods' UI in the renderer (vk_modui.cpp): the snapshot the host publishes (MkwVkHost.ui_snapshot, version 45;
// gpu/vk/modui_snapshot.h) laid out (modui_layout.h) and drawn with Dear ImGui in the Insert menu's style (vk_ui.h): the HUD
// over the game, windows over it with the input while one has the focus, and each mod's settings page for the Mods tab.
// What a player does comes back to the mod as events (MkwVkHost.ui_post). docs/modding/ui-channel.md; the rules in docs/dev/reference/architecture.md
// section 14. With no mod UI none of this does anything: one call to the host a present, which returns NULL.
#pragma once

#include <string>

struct MkwVkPointer;   // (vk_api.h)

namespace mkwvk {
namespace ui {
struct Ctx;
}

/// Once a present, on the thread that presents, before the menu reads its keys (menu_tick): the newest snapshot, and a focused
/// window's keys, controller, mouse and text (taken before the menu sees them: Esc closes the window, not opens the menu)
void modui_tick();
/// Something of the mods' to draw over the game this present (a HUD root or a window)
bool modui_shown();
/// The HUD and the windows, over the game and under the menu (menu_open: drawn as it is, no window has the input)
void modui_draw(ui::Ctx& c, bool menu_open);
/// A mod window has the focus and the menu is closed: the game gets no input (MkwVkRenderer.option 1). Any thread
bool modui_captures_input();
/// A mod window has the focus, the menu open over it or not: the mouse stays let go (menu_tick tells the window). The
/// thread that presents
bool modui_window_focused();
/// A mod window's text field has the keyboard: the menu leaves MkwVkHost.take_text to it
bool modui_owns_text();
/// ((longshot) UI2, vk_ui2.cpp) A window of the old mods' UI has the focus (passInput or not; UI2's not counted)
bool modui_own_focus();
/// ((longshot) UI2) The pointer as modui_tick read it this present (MkwVkHost.pointer, whose read clears its presses): -1 not
/// read (ui2_tick reads it then), 0 read and not over the window, 1 read, into *out
int modui_pointer_read(MkwVkPointer* out);
/// The mod (its manifest id) has a settings page mounted
bool modui_has_settings(const char* mod_id);
/// Its settings page drawn in (x0, y0)-(x1, y1), the window's pixels, scrolled by *scroll (virtual px; the page's height in
/// *content_h): the Mods tab's page area (vk_menu.cpp draw_mod_page_view), the Insert menu's body (menu_host_draw). focused:
/// the page has the menu's keys, its controls recorded for modui_settings_input and its focused one drawn selected, and
/// kept in view: *scroll (or the Scroll it is in) moved for the next drawing. Its Scrolls and Lists scroll, a Scroll's
/// selected child kept in view as in a window
void modui_draw_settings(ui::Ctx& c, const char* mod_id, float x0, float y0, float x1, float y1, float* scroll, float* content_h,
                         bool focused = false);
/// The Mods tab's keys for the settings page drawn focused last (the menu is open, so no mod window has the input): Up, Down,
/// Left and Right move the focus or change a Choice, Slider or Toggle, ok presses a Button or a List's item. A TextInput is
/// typed by the menu's own field (modui_settings_text below); a Keybind is bound in windows, not here yet. 1 when a key was used
bool modui_settings_input(bool up, bool down, bool left, bool right, bool ok);
/// The menu's Back (Esc, B, a right click) on the settings page drawn focused last: its control whose focusKey is "@no" (a
/// question's Cancel) or "@back" (a page's Back) pressed. False when it has neither: the menu closes, as on its own tabs
bool modui_settings_back();
/// The menu's tab keys (LB and RB, Q and E) on that page: its first Tabs moved to the tab before (dir < 0) or after, wrapping,
/// a change to the mod (or the renderer's own choice for an uncontrolled one). False when the page has no Tabs
bool modui_settings_tab(int dir);
/// The help of that page's focused control ("" none): the menu's help box shows it
const char* modui_settings_help();
/// The name of that page's focused control ("" none): its label, else its title, else its first Text's (a Button's words).
/// The menu's help box shows it as its title, as the menu's own rows name themselves there
std::string modui_settings_title();
/// The next modui_draw_settings' first Tabs (in reading order) has its strip on the menu's banner, not in the page: no
/// room is kept for it there, and modui_draw_settings_tab_bar draws it after the page (the menu's own tabs, as its own
/// drawing has them). For that drawing alone
void modui_settings_tabs_away(bool away);
/// That strip, of the page drawn focused last, centred in (x0, y0)-(x1, y1) (the banner, pixels) with the tab keys' caps
/// at its ends; its titles chosen by a click. False when that page had none (nothing drawn: the menu draws its own)
bool modui_draw_settings_tab_bar(ui::Ctx& c, float x0, float y0, float x1, float y1);
/// (12) Delete on that page's focused input: its default asked for (an onReset). False when it takes none
bool modui_settings_reset();
/// (12) That page's focused control is a Keybind that takes a gamepad's button (pad)
bool modui_settings_keybind_pad();
/// (12) The game's name of the Switch button a gamepad input pressed now is bound to ("a", "zl", "dpadUp"; the player's
/// own bindings), nullptr for none: what a pad Keybind takes. pressed: HOS_PAD_* bits
const char* modui_pad_button_name(uint32_t pressed);
/// (12) The mouse on that page (the menu's pixels, as its own rows'): over a control focuses it, a click activates it,
/// a Slider's track or a Compare's box sets it. True when it took it
bool modui_settings_pointer(int mx, int my, uint32_t pressed);
/// That page's focused control's focusKey ("" none): the host's own keys, "@close" (Enter closes the menu)
const char* modui_settings_focus_key();
/// That page's focused control is a Keybind: the menu waits for a key to bind (vk_menu.cpp menu_host_tick), then
/// modui_settings_keybind_set. Generic: any mod's Keybind on a page the menu hosts
bool modui_settings_keybind();
/// The key (its name, "" none) set into that Keybind, as a window's capture does: a change to the mod. False when the focus
/// is on no Keybind any more
bool modui_settings_keybind_set(const char* name);
/// The settings page's focused control (the page drawn focused last) is a TextInput: true, with its text now and its
/// maxLength (0 the default). The menu types it in its own field (vk_menu.cpp mods_settings_type)
bool modui_settings_text(std::string* text, int* max_length);
/// The menu's field's text set into that TextInput, as a window's Enter does: a change and a submit, to the mod that
/// listens for them. False when the focus is on no TextInput any more
bool modui_settings_text_set(const char* text);
/// While the menu's field types into that TextInput, its text and caret, drawn in the TextInput's place (nullptr: its own
/// text again). Set before each modui_draw_settings, which uses it for that drawing alone
void modui_settings_typing(const char* text, size_t caret);
/// (snapshot version 10) The mod (its manifest id) has a debug page mounted, open or not: its page in the Mods tab has the
/// Debug line and the Open debug page key (gpu/vk/modpage.h MKWVK_MOD_SETTING_DEBUG_KEY)
bool modui_has_debug(const char* mod_id);
/// The mods with a debug page, their ids one a line, as the last snapshot taken lists them: the menu reads their keys again
/// when it changes (vk_menu.cpp mods_debug_keys)
const std::string& modui_debug_mods();
/// Its debug page is open (drawn: fullscreen, with the focus)
bool modui_debug_open(const char* mod_id);
/// The player opens it (the Debug line, from_menu: its close then opens the menu on the mod's page again, vk_menu.h
/// menu_mods_debug_closed; or its key): the host opens it, from a snapshot or two later, and the mod hears onOpen. False
/// when it has none, or it is open
bool modui_open_debug(const char* mod_id, bool from_menu);
/// Its key again while it is open: closed as Esc closes it
void modui_close_debug(const char* mod_id);
/// A key's name as a Keybind and a declared keybind setting name it ("F6", "K", "Space"); nullptr for a key with none
const char* modui_key_name(int vk);

}  // namespace mkwvk
