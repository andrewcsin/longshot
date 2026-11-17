// The Link's colours module's (gpu/vk/menu/link_colours.cpp, #1616) text that the rest of the menu uses: vk_menu.cpp's row cell and
// page show the colour the way the row's value cell does.
#pragma once

namespace mkwvk {
/// The Link's colours row's value: the game's own (v < 0), or the colour as #RRGGBB (look_picker.h format_hex)
const char* tx_link_tunic(int v);
} // namespace mkwvk
