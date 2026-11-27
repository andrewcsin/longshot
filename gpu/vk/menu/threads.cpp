// The Insert menu's rows for the renderer's threads and queues (#1633), in the Debug tab's Developer section: Threaded
// rendering (threaded_rendering.h: the render thread and the recorder thread, one row: On both, Auto by the cores, Off; its
// texts V-Sync's, tx_vsync; read once at the start, vk_menu.cpp threaded_choice) and Present queue (the presents on a queue of
// their own, vk_main.cpp create_device; off by default since #1549, here so a player can try it; RX_VK_PRESENT_QUEUE holds it
// for the run).
#include "menu_module.h"

#include "threaded_rendering.h"
#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#endif

namespace mkwvk {

namespace {
/// (the Present queue row's line while RX_VK_PRESENT_QUEUE holds it, as RX_VK_ASTC_RGBA8 the ASTC row)
const char* hn_present_queue(int, int variant) {
    const char* e = getenv("RX_VK_PRESENT_QUEUE");
    return variant <= 0 && e && *e ? "Set by RX_VK_PRESENT_QUEUE (longshot_env.txt or the environment): remove that line to choose here."
                                   : nullptr;
}
} // namespace

/// (#2434 f) Why present_queue cannot change here now (a text key), nullptr when it can: its row's locked() and the capabilities'
static const char* lock_present_queue() { return hn_present_queue(0, -1); }


#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot, a restart row's from the start's; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(threads_rows, "threaded_rendering", "present_queue") {
    take_setting(opts.threaded_rendering, at_start.threaded_rendering, 0, 2);
    take_setting(opts.present_queue, at_start.present_queue, 0, 1, lock_present_queue);
}
#endif

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: the locks above, by their keys, for the capabilities' locked list apart from the rows)
MENU_LOCK(lock_present_queue, "present_queue")
#endif

} // namespace mkwvk
