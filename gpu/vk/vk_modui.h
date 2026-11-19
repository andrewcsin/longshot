// (longshot) Script mods' UI in the renderer (vk_modui.cpp): the snapshot the host publishes (MkwVkHost.ui_snapshot, version 38;
// gpu/vk/modui_snapshot.h) laid out (modui_layout.h) and drawn with Dear ImGui in the Insert menu's style (vk_ui.h): the HUD
// over the game, windows over it with the input while one has the focus, and each mod's settings page for the Mods tab.
// What a player does comes back to the mod as events (MkwVkHost.ui_post). docs/modding/ui-channel.md; the rules in docs/dev/reference/architecture.md
// section 14. With no mod UI none of this does anything: one call to the host a present, which returns NULL.
#pragma once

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
/// A mod window's text field has the keyboard: the menu leaves MkwVkHost.take_text to it
bool modui_owns_text();
/// The mod (its manifest id) has a settings page mounted
bool modui_has_settings(const char* mod_id);
/// Its settings page drawn in (x0, y0)-(x1, y1), the window's pixels, scrolled by scroll (virtual px; the page's height in
/// *content_h): for the Mods tab's page area.
/// TODO(Modding API M4 piece 7): the Mods tab (vk_menu.cpp draw_mods) calls it for the selected mod, and gives it its keys
/// (the page's focus and events), once the Mods tab's rework on its own branch has the page area for it
void modui_draw_settings(ui::Ctx& c, const char* mod_id, float x0, float y0, float x1, float y1, float scroll, float* content_h);

}  // namespace mkwvk
