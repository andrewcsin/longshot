#pragma once

#include <cstdint>

namespace mkwvk {
namespace ui { struct Ctx; }
namespace menu_hit { struct Hit; struct Map; }

namespace reshade_menu {
bool comparing();
void draw_comparison(ui::Ctx& c, menu_hit::Map& hits);
bool update_comparison(int horizontal, int vertical, bool confirm, bool cancel, const menu_hit::Hit& click);

bool editing_params();
bool editor_wants_text();
void open_editor(bool from_menu);
void close_editor();
void draw_editor(ui::Ctx& c, menu_hit::Map& hits);
bool update_editor(int horizontal, int vertical, bool confirm, bool cancel, bool reset_key, bool fast, bool peek_original,
                   int wheel, const menu_hit::Hit& click, bool mouse_down, float mx, const menu_hit::Map& hits,
                   const uint32_t* typed, int typed_n, bool pad_add_char, bool pad_del_char,
                   bool* close_overlay);
}
}
