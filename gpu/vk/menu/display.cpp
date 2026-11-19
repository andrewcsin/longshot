// The Insert menu's display rows (#1633), in the Graphics tab's Screen section around Fullscreen monitor (which stays
// vk_menu.cpp's, with its monitor list): fullscreen or a window, V-Sync, and the filter the picture is scaled to the window
// with. V-Sync's text is also Threaded rendering's (tx_vsync, menu_module.h).
#include "menu_module.h"

#include <algorithm>
#include <string>

namespace mkwvk {

const char* tx_vsync(int v) {
    static const char* const t[] = {"Auto", "On", "Off"};
    return t[std::clamp(v, 0, 2)];
}

namespace {
const char* hn_vsync(int v, int variant) {
    static const char* const t[] = {
        "No tearing and no wait where the driver allows it (mailbox); otherwise as On, or on Windows as Off.",
        "Each frame waits for the display's refresh: no tearing, at most the display's rate.",
        "Each frame is shown at once: the least delay, and it can tear. Where the driver cannot, as Auto."};
    if (variant == 1 || (variant < 0 && display_vsync_env())) {
        static char b[96];
        snprintf(b, sizeof b, "%s is set: it chooses for this run.", display_vsync_env() ? display_vsync_env() : "RX_VK_FIFO or RX_VK_IMMEDIATE");
        return b;
    }
    return variant <= 0 ? t[std::clamp(v, 0, 2)] : nullptr;
}
/// The Window scaling filter row's value: its filter, or that none is needed (the saved value stays, for another window size)
const char* tx_filter(int v) { return display_filter_needed() ? display_upscale_text(v) : "Not needed (window = output)"; }
/// The Window scaling filter: its filter, or that none is needed at this window's size
const char* hn_filter(int v, int variant) {
    static const char* const t[] = {"The plain copy.", "Sharper.", "Sharper still; can ring on edges."};
    static const char* const none = "The window is the Output resolution's size: nothing to scale. The choice is kept for "
                                    "another size.";
    if (variant < 0) return display_filter_needed() ? t[std::clamp(v, 0, 2)] : none;
    return variant == 0 ? t[std::clamp(v, 0, 2)] : variant == 1 ? none : nullptr;
}
} // namespace

MENU_MODULE(display) {
    menu::tab("graphics")
        .row({.key = "fullscreen",
              .label = "Fullscreen",
              .help = "Fills the whole screen with the game, without the window's border. The same as F11.",
              .kind = menu::Kind::Toggle,
              .value = &opts.fullscreen,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::before("fullscreen_monitor"))
        .row({.key = "vsync",
              .label = "V-Sync",
              .help = "Whether a frame waits for the display's refresh before it is shown. Changes at once.",
              .value = &opts.vsync,
              .lo = 0, .hi = 2,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_vsync(v)); },
              .hint = hn_vsync}, menu::after("fullscreen_monitor").order(10))
        .row({.key = "upscaling",
              .label = "Window scaling filter",
              .help = "How the finished picture is scaled to the window, when its size differs from the Output resolution.",
              .value = &opts.upscale,
              .lo = 0, .hi = 2,
              .text = [](int v) { return std::string(tx_filter(v)); },
              .hint = hn_filter}, menu::after("fullscreen_monitor").order(20));
}

} // namespace mkwvk
