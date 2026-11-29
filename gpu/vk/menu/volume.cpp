// The Insert menu's game volume rows (#1633): the Audio tab's first two, how loud the game plays and whether it is
// silent while another window has the focus; then Pause in background, the game held there (host/background_pause.c),
// which turns Controller in background off (menu/controller.cpp locks that row while it is on).
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
MODULE_HINTS(hn_pause_background, 0, "The game keeps running behind other windows.",
             "Controller in background is off while this is on.")
} // namespace

MENU_MODULE(volume) {
    menu::tab("audio")
        .row({.key = "volume",
              .label = "Volume",
              .help = "How loud the game plays. The game's own sound settings and Windows' volume still apply.",
              .kind = menu::Kind::Slider,
              .value = &opts.volume,
              .lo = 0, .hi = 100,
              .step = 5,
              .preset_exempt = true,
              .text = menu_text::percent}, menu::before("output_device"))
        .row({.key = "mute_in_background",
              .label = "Mute in background",
              .help = "Silences the game while another window has the focus. The sound comes back when you switch to the game.",
              .kind = menu::Kind::Toggle,
              .value = &opts.mute_background,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::before("output_device"))
        .row({.key = "pause_in_background",
              .label = "Pause in background",
              .help = "Stops the game while another window has the focus or the game's window is minimised: no picture, no "
                      "sound, and the PC's processor and graphics card left nearly idle. It goes on where it was when you "
                      "switch back. Turns Controller in background off: a paused game can't be played from behind.",
              .kind = menu::Kind::Toggle,
              .value = &opts.pause_background,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .hint = hn_pause_background,
              .on_change = [](int v) { if (v) opts.pad_background = 0; }}, menu::before("output_device"));
}

} // namespace mkwvk
