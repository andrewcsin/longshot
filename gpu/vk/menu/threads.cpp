// The Insert menu's rows for the renderer's threads and queues (#1633), in the Debug tab's Developer section: Threaded
// rendering (threaded_rendering.h: the render thread and the recorder thread, one row: On both, Auto by the cores, Off; its
// texts V-Sync's, tx_vsync; read once at the start, vk_menu.cpp threaded_choice) and Present queue (the presents on a queue of
// their own, vk_main.cpp create_device; off by default since #1549, here so a player can try it).
#include "menu_module.h"

#include "threaded_rendering.h"
#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#endif

namespace mkwvk {

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot, a restart row's from the start's; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(threads_rows, "threaded_rendering", "present_queue") {
    take_setting(opts.threaded_rendering, at_start.threaded_rendering, 0, 2);
    take_setting(opts.present_queue, at_start.present_queue, 0, 1);
}
#endif

} // namespace mkwvk
