// The Insert menu's HDR section (#1633): the Graphics tab's heading, after Screen. Its rows are the hdr system mod's
// settings (game/mods/hdr: HDR, paper white, peak brightness, contrast, tone mapper), drawn by menu/game_rows.cpp in
// this section; the renderer takes their values from the settings snapshot (vk_menu.cpp menu_settings_apply) and keeps
// the HDR row's hint, why HDR on stays SDR, which only the device knows (hdr_sdr_hint).
#include "menu_module.h"

#include <string>

namespace mkwvk {

const char* tx_hdr(int v) { return v == 1 ? "Expanded" : v == 2 ? "Native (the game's)" : "Off"; }

MENU_MODULE(hdr) { menu::tab("graphics").heading("hdr", "HDR", menu::after("screen")); }

} // namespace mkwvk
