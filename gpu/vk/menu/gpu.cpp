// The Insert menu's GPU and memory section (#1633): the Graphics tab's last, the rows to change when something is wrong
// or on a card short of memory. GPU device, the graphics card the game runs on: vk_main.cpp pick_device counts the cards
// (gpu_device_names) and vk_menu.cpp menu_set_gpu_count sets the row's top to them and finds the card the options file saved
// (gpu_device_id=, gpu_choice.h). The card names ask the renderer: fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK:
// menu_module.h). On the Debug tab's Developer section, two of the same kind: Robust buffers (bounds-checked reads) and
// ASTC as RGBA8 (an AMD texture workaround that takes far more video memory; RX_VK_ASTC_RGBA8 holds it for the run).
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#include "vk_internal.h"   // (gpu_device_names: vk_main.cpp pick_device)
#endif

#include <cstdio>
#include <string>

namespace mkwvk {

namespace {
/// (the ASTC as RGBA8 row's line while RX_VK_ASTC_RGBA8 holds it: the old readme's way, still in some longshot_env.txt files)
const char* hn_astc_rgba8(int, int variant) {
    return variant <= 0 && getenv("RX_VK_ASTC_RGBA8") ? "Set by RX_VK_ASTC_RGBA8 (longshot_env.txt or the environment): remove that line to choose here."
                                       : nullptr;
}
#ifndef MENU_LAYOUT_ONLY
#endif
} // namespace

/// (#2434 f) Why astc_as_rgba8 cannot change here now (a text key), nullptr when it can: its row's locked() and the capabilities'
static const char* lock_astc_as_rgba8() {   // (why: its line while the switch holds it, hn_astc_rgba8)
    return getenv("RX_VK_ASTC_RGBA8") ? hn_astc_rgba8(0, -1) : nullptr;
}


#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot, a restart row's from the start's; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(gpu_rows, "gpu_device", "robust_buffers", "astc_as_rgba8") {
    take_setting(opts.gpu_device, at_start.gpu_device, 0, 8);
    take_setting(opts.robust, at_start.robust_buffers, 0, 2);
    take_setting(opts.astc_rgba8, at_start.astc_as_rgba8, 0, 1, lock_astc_as_rgba8);
}
#endif

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: the locks above, by their keys, for the capabilities' locked list apart from the rows)
MENU_LOCK(lock_astc_as_rgba8, "astc_as_rgba8")
#endif

} // namespace mkwvk
