// The Insert menu's input recordings (issue 1113, host/input_movie.c), on the Debug tab's Developer rows after Save my
// pipeline list (the tab draws its rows itself: vk_menu.cpp debug_rows, the tools' group and then the Developer's): Record
// input starts a recording of everything the player's input does to the game (the controller, the gyroscope, the mouse
// camera, the Debug tools' actions and rows) from Link's next update, and stops it; Play last recording gives the game that
// recording, from where Link stands on its map, with Drift correction's choice (HOS_INPUT_SYNC's, the switch's for a
// playback from the switches). Recordings go to the player's folder, recordings/. The rows work with the Debug tools on or
// off. Fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK).
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_input_sync(int v) {
    static const char* const names[] = {"Off", "Every update", "Every second", "Every 5 s"};
    return names[v >= 0 && v < 4 ? v : 1];
}
MODULE_HINTS(hn_input_sync, 0,
             "Off: a replay puts nothing back, so it shows exactly where the game first goes its own way.",
             "Link and the camera are put back on the recording at every update while Link is within 1 m of it.",
             "Link and the camera are put back on the recording once a second while Link is within 1 m of it.",
             "Link and the camera are put back on the recording every 5 seconds while Link is within 1 m of it.")

#ifndef MENU_LAYOUT_ONLY
std::string clock_text(int frames) {
    char b[32];
    snprintf(b, sizeof b, "%d:%02d", frames / 3600, frames / 60 % 60);
    return b;
}
/// Record input's value cell: what A or Enter does, or the recording's length so far
std::string record_cell() {
    const MenuInputStatus s = menu_input_status();
    if (s.mode == 1) return s.started ? "Recording " + clock_text(s.frame) : "Starting...";
    if (s.mode == 2) return "Playing";
    return "Start";
}
/// Play last recording's value cell: where the playback is, or what A or Enter does
std::string play_cell() {
    const MenuInputStatus s = menu_input_status();
    if (s.mode == 2) {
        if (!s.started) return "Starting...";
        if (s.held) return "Waiting for the load";
        return (s.diverged ? "Diverged " : "Playing ") + clock_text(s.frame) + " / " + clock_text(s.end);
    }
    if (s.mode == 1) return "Recording";
    return s.has_last ? "Play" : "None recorded";
}
/// Under their help: the file and how the last playback went
const char* hn_record(int, int variant) {
    if (variant > 0) return nullptr;
    static std::string text;
    const MenuInputStatus s = menu_input_status();
    if (variant == 0) return "Recording to user/recordings/20261231-235959-a_map_name_of_some_length.jsonl";
    if (!s.path[0]) return nullptr;
    text = std::string(s.mode == 1 ? "Recording to " : "Last recording: ") + s.path;
    return text.c_str();
}
const char* hn_play(int, int variant) {
    if (variant > 0) return nullptr;
    static std::string text;
    const MenuInputStatus s = menu_input_status();
    if (variant == 0) return "Diverged at 12:34: Link 1.234 m from the recording; 123 corrections, the largest 0.123 m";
    if (s.mode != 2) return s.refused ? s.refused : nullptr;
    char b[160];
    snprintf(b, sizeof b, "%s%u corrections, the largest %.3f m", s.diverged ? "Diverged: nothing put back since. " : "",
             s.syncs, (double)s.largest);
    text = b;
    return text.c_str();
}
void record_press() { menu_input_record(menu_input_status().mode != 1); }
void play_press() { menu_input_play(menu_input_status().mode != 2); }
#endif
} // namespace

MENU_MODULE(input_recording) {
    menu::tab("debug")
        .row({.key = "record_input",
              .label = "Record input",
              .help = "Records everything your input does to the game from Link's next update until you stop it: the "
                      "controller, motion, the mouse camera and the Debug tools' teleports and switches. For tests and bug "
                      "reports: Play last recording gives it back. The file goes in your folder, recordings.",
              .kind = menu::Kind::Action,
              .text = MENU_HOOK([](int) { return record_cell(); }),
              .hint = MENU_HOOK(hn_record),
              .on_activate = MENU_HOOK(record_press),
              .verb = "Record"}, menu::after("save_pipeline_list").order(10))
        .row({.key = "play_last_recording",
              .label = "Play last recording",
              .help = "Gives the game the last recording, from where it started: Link is put there first, on the same map. "
                      "Your controller does nothing until it ends or you stop it here.",
              .kind = menu::Kind::Action,
              .text = MENU_HOOK([](int) { return play_cell(); }),
              .hint = MENU_HOOK(hn_play),
              .on_activate = MENU_HOOK(play_press),
              .verb = "Play"}, menu::after("save_pipeline_list").order(20))
        .row({.key = "drift_correction",
              .label = "Drift correction",
              .help = "How often a replay puts Link and the camera back on the recording while they are close to it. The "
                      "game does not always run the same twice; Off shows where it first goes its own way.",
              .value = &opts.input_replay_sync,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_input_sync(v)); },
              .hint = hn_input_sync}, menu::after("save_pipeline_list").order(30));
}

} // namespace mkwvk
