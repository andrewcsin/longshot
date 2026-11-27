// The Insert menu's Controller speaker (host/pad_speaker.c): on the Audio tab, the row that opens its page; on that page,
// the speaker's volume, the sync between it and the TV and headphones in the controller's jack. Where each kind of the
// game's sounds plays is the controller-speaker system mod's rows (game/mods/controller-speaker, drawn by
// gpu/vk/menu/game_rows.cpp). The keys are longshot_options.ini's pad_speaker_* lines and the host's HOS_PAD_SPEAKER_*
// switches' names; the host reads the values by gpu/vk/vk_api.h's HOS_OPT_PAD_SPEAKER_* (gpu/vk/vk_replay.cpp).
#include "menu_module.h"

#include <string>

#ifndef MENU_LAYOUT_ONLY
#include "menu/settings_apply.h"   // (#2434 f: MENU_SETTINGS)
#endif

namespace mkwvk {

namespace {
// (above 0 the controller waits, below 0 the TV's copy of its sounds does)
std::string tx_sync(int v) {
    if (v < 0) return mtext::make("TV waits %d ms", -v);
    if (v > 0) return mtext::make("Controller waits %d ms", v);
    return mtext::make("%d ms", 0);
}

} // namespace

MENU_MODULE(controller_speaker) {
    menu::tab("audio")
        .row({.key = "@Controller speaker",
              .label = "Controller speaker",
              .help = "Plays Navi and other game sounds on a DualSense's own speaker, or on headphones in its jack: which "
                      "sounds, and how loud. The controller must be on a USB cable. Wireless: works with a Pico 2 W dongle "
                      "running DS5Dongle (awalol).",
              .kind = menu::Kind::Page,
              .opens = "controller_speaker"}, menu::after("audio_output"));
    menu::page("controller_speaker")
        .row({.key = "pad_speaker_volume",
              .label = "Speaker volume",
              .help = "How loud the controller's speaker plays. A short tone plays on it when you change this.",
              .value = &opts.pad_speaker_volume,
              .lo = 0, .hi = 200, .step = 10,
              .preset_exempt = true,
              .stops_at_ends = true,
              .text = menu_text::percent, .unit = "%"}, menu::order(10))
        .row({.key = "pad_speaker_sync",
              .label = "Controller sync",
              .help = "Lines up the sounds set to Controller + TV. If the controller plays later than the TV, go below 0: the "
                      "TV waits. If the TV plays later, go above 0: the controller waits.",
              .value = &opts.pad_speaker_sync,
              .lo = -100, .hi = 150, .step = 10,
              .preset_exempt = true,
              .stops_at_ends = true,
              .text = tx_sync}, menu::order(20))
        .row({.key = "pad_speaker_headphones",
              .label = "Headphones on the controller",
              .help = "With headphones in the controller's jack. All sound: the whole game plays on them and the TV is silent, "
                      "as on the console. Controller sounds: only the sounds set to play on the controller go to them. Off: "
                      "they are left out.",
              .value = &opts.pad_speaker_headphones,
              .lo = 0, .hi = 2,
              .choices = {"Off", "Controller sounds", "All sound"},
              .preset_exempt = true}, menu::order(30))
        .row({.key = "pad_speaker_headphone_volume",
              .label = "Headphone volume",
              .help = "How loud the headphones in the controller's jack play.",
              .value = &opts.pad_speaker_headphone_volume,
              .lo = 0, .hi = 100, .step = 10,
              .preset_exempt = true,
              .stops_at_ends = true,
              .text = menu_text::percent, .unit = "%"}, menu::order(40));
}

#ifndef MENU_LAYOUT_ONLY
// (#2434 f: these rows' values from the game's snapshot; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(controller_speaker_rows, "pad_speaker_volume", "pad_speaker_sync", "pad_speaker_headphones", "pad_speaker_headphone_volume") {
    take_setting(opts.pad_speaker_volume, now.pad_speaker_volume, 0, 200);
    take_setting(opts.pad_speaker_sync, now.pad_speaker_sync, -100, 150);
    take_setting(opts.pad_speaker_headphones, now.pad_speaker_headphones, 0, 2);
    take_setting(opts.pad_speaker_headphone_volume, now.pad_speaker_headphone_volume, 0, 100);
}
#endif

} // namespace mkwvk
