// What a page a module draws itself asks of the ImGui menu (vk_menu.cpp defines these): its banner, its column, the
// mouse's map of the controls drawn. Renderer code: a module includes it under #ifndef MENU_LAYOUT_ONLY (menu/progress.cpp).
#pragma once
#include "vk_api.h"
#include "vk_menu_hit.h"
#include "vk_ui.h"

namespace mkwvk {
/// The banner with a page's title in the middle (right: a word at its right end, nullptr none), its height
float title_banner(ui::Ctx& c, const char* title, const char* right);
/// The menu's column (*x0 to *x1) and the help box's place beside it (*hx0 to *hx1; over the column's foot when *narrow)
void columns(const ui::Ctx& c, float* x0, float* x1, float* hx0, float* hx1, bool* narrow);
/// The column's backing from top down
void column(ui::Ctx& c, float x0, float x1, float top);
/// The menu's controls as last drawn: a page adds its own as it draws them, its input asks it (menu_hit::Map::at)
extern menu_hit::Map hits;

/// A value cell of n parts side by side, the menu's On/Off halves widened (Not done, Part done, Done), the chosen one
/// filled (-1: none), its text px high
void segments_cell(ui::Ctx& c, ImVec2 a, ImVec2 b, const char* const* labels, int n, int chosen, bool sel, float px);
/// A value cell of one choice with arrows at its ends (left, right: whether it steps that way), gold when selected; fixed:
/// shown only; its text text_px high
void choice_cell(ui::Ctx& c, ImVec2 a, ImVec2 b, const std::string& value, bool sel, bool left, bool right, bool fixed = false,
                 float text_px = 18);

/// The scroll bar at x, beside a list of n lines of which shown fit, the first shown at `first` (none when all fit)
void page_scroll_bar(ui::Ctx& c, float x, float top, float bottom, int n, int shown, float first);
/// A page's search field (the menu's text field: typed into while it has the keyboard, Enter keeps the text, Esc puts it
/// back as it was): its text ("" none), whether it has the keyboard now, the keyboard given to it, its text cleared
const char* page_search_text();
bool page_search_typing();
int page_search_caret();   // (where it types, in characters)
void page_search_start();
void page_search_clear();

/// One of the Inventory editor's items by its pouch name: how many Link has (-1 not known), *label its name in the editor
int menu_inventory_count(const char* pouch, const char** label);

// (gpu/vk/menu/progress.cpp: the Debug tools' Progress page, vk_menu.cpp's page 6)
void progress_page_enter();
/// the Progress page's RomFS read started (once), as the Debug tab shows: done or nearly by the time the page opens
void progress_page_prepare();
void progress_page_draw(ui::Ctx& c);
/// The page's input for a frame; true when it goes back to the Debug tab
bool progress_page_input(const bool* press, bool tab_left, bool tab_right, bool mouse, const MkwVkPointer& ptr, int mx, int my,
                         bool& changed);
} // namespace mkwvk
