// What a module of the Insert menu includes (#1633): the model (menu_model.h) and the options its rows set (vk_menu.h's
// Options, opts). A module is one feature's rows in a file of gpu/vk/menu/ (one day, its feature's own folder): it describes
// them with MENU_MODULE and says where they go among the core's sections and rows (vk_menu.cpp: "graphics", "audio",
// "gameplay", "controls", "nfc", "debug"; sections "resolution", "framegen", "screen", "detail", "gpu", "developer"; a row by
// its ini key). docs/development.md, "A row of the Insert menu", says how.
#pragma once

#include "menu_model.h"
#include "vk_menu.h"

#include <cstdio>
#include <string>

namespace mkwvk {
// (texts a module's rows share with the rest of the menu)
const char* tx_hdr(int v);   // (menu/hdr.cpp: the HDR row's choice, also on the pipeline share's line)
const char* hdr_sdr_hint(int v, int variant);   // (vk_menu.cpp: why HDR on stays SDR, which the device knows)

namespace menu_text {
/// A percentage, "%d%%": the translations match a value's text against its printf format
inline std::string percent(int v) {
    char b[16];
    snprintf(b, sizeof b, "%d%%", v);
    return b;
}
/// A row's hints from a table, the value lo first (nullptr: none for that value): hint(v, -1) the one now, hint(v, 0) the
/// one v can have, as vk_menu.cpp's hint_in
inline const char* hint_in(const char* const* t, int n, int lo, int v, int variant) {
    return variant <= 0 && v - lo >= 0 && v - lo < n ? t[v - lo] : nullptr;
}
} // namespace menu_text
} // namespace mkwvk

/// A module's row's hints, one a value from lo (as vk_menu.cpp's MENU_HINTS): MODULE_HINTS(hn_x, 0, "...", nullptr, "...")
#define MODULE_HINTS(fn, lo, ...)                                                                                            \
    const char* fn(int v, int variant) {                                                                                     \
        static const char* const t[] = {__VA_ARGS__};                                                                        \
        return ::mkwvk::menu_text::hint_in(t, (int)(sizeof t / sizeof t[0]), lo, v, variant);                                \
    }
