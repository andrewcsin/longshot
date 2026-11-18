// What a module of the Insert menu includes (#1633): the model (menu_model.h) and the options its rows set (vk_menu.h's
// Options, opts). A module is one feature's rows in a file of gpu/vk/menu/ (one day, its feature's own folder): it describes
// them with MENU_MODULE and says where they go among the core's sections and rows (vk_menu.cpp: "graphics", "audio",
// "gameplay", "controls", "nfc", "debug"; sections "resolution", "framegen", "screen", "detail", "gpu", "developer"; a row by
// its ini key). docs/development.md, "A row of the Insert menu", says how.
#pragma once

#include "menu_model.h"
#include "vk_menu.h"

namespace mkwvk {
// (texts a module's rows share with the rest of the menu)
const char* tx_hdr(int v);   // (menu/hdr.cpp: the HDR row's choice, also on the pipeline share's line)
const char* hdr_sdr_hint(int v, int variant);   // (vk_menu.cpp: why HDR on stays SDR, which the device knows)
} // namespace mkwvk
