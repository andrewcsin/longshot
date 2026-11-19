// The Insert menu's GPU and memory section (#1633): the Graphics tab's last, the rows to change when something is wrong
// or on a card short of memory. GPU device, the graphics card the game runs on: vk_main.cpp pick_device counts the cards
// (gpu_device_names) and vk_menu.cpp menu_set_gpu_count sets the row's top to them and finds the card the options file saved
// (gpu_device_id=, gpu_choice.h). The card names ask the renderer: fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK:
// menu_module.h).
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"   // (gpu_device_names: vk_main.cpp pick_device)
#endif

#include <cstdio>
#include <string>

namespace mkwvk {

namespace {
#ifndef MENU_LAYOUT_ONLY
const char* tx_gpu(int v) {
    static char buf[300];
    const int idx = v - 1;
    if (v <= 0) snprintf(buf, sizeof buf, "Auto");
    else if (idx < (int)gpu_device_names.size()) snprintf(buf, sizeof buf, "%d: %s", idx, gpu_device_names[idx].c_str());
    else snprintf(buf, sizeof buf, "%d: Device %d", idx, idx);
    // (the whole name shows: the selected row slides through it, see marquee_pos)
    return buf;
}
#endif
MODULE_HINTS(hn_gpu, 0, "The best dedicated GPU.")
} // namespace

MENU_MODULE(gpu) {
    menu::tab("graphics")
        .heading("gpu", "GPU and memory", menu::after("detail"))
        .row({.key = "gpu_device",
              .label = "GPU device",
              .help = "Which graphics card the game runs on. Applies after a restart.",
              .value = &opts.gpu_device,
              .lo = 0, .hi = 8,
              .restart = true,
              .preset_exempt = true,
              .text = MENU_HOOK([](int v) { return std::string(tx_gpu(v)); }),
              .hint = hn_gpu});
}

} // namespace mkwvk
