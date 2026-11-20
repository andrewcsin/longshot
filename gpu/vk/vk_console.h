// (longshot) The developer console in the game: a Quake-style drop-down over the picture while Debug tools is on (design:
// reports/DevConsole.md, section 5; docs/dev/reference/console.md has the commands). Drawn with Dear ImGui in the menu's pass (vk_menu.cpp's
// menu_record and menu_record_image call draw), in a monospace face; its keys, text and controller come from menu_tick (tick).
// The model is gpu/vk/console_ui.h, the geometry console_layout.h, the draw calls console_draw.h, the way to the registry
// console_pump.h; this file puts them together with Dear ImGui and the host.
#pragma once

#include <cstdint>

#include "vk_api.h"
#include "vk_ui.h"

namespace mkwvk::console {

/// What the menu tells the console at each drawing
struct Frame {
    bool pad = false;            // a controller was the last input (the picker, at least Half high)
    int height = 1;              // con_height: 0 Third, 1 Half, 2 Full
    int notify = 2;              // con_notifytime: 0 Off, 1 3 s, 2 5 s, 3 8 s
    const char* version = "";    // ("Longshot v3.0.0-rc.1": the Insert menu banner's)
    float fps_left_min = 0;      // the FPS counter's column at the top left ends here (window pixels), 0: none there
    float fps_right_max = 1e9f;  // ... or at the top right starts here: the notify strip stays clear of it
};

/// Whether anything is to be drawn now: the plate moving or open, or a notify line alive (menu_record's early-out)
bool wants_frame(int64_t now_ms, int notify);
/// The plate and the notify lines, into c's draw list. Nothing while closed and at rest with no line alive
void draw(ui::Ctx& c, const Frame& f, int64_t now_ms);
/// The sizes (pixels) of the console's text at the unit s, for the font atlas to bake ahead (vk_imgui.cpp prebake)
int prebake_sizes(float s, float* out, int max);

/// The keys menu_tick reads each tick, by their place in its tables (its presses are edges, a held key is down now)
enum Key {
    kInsert, kUp, kDown, kLeft, kRight, kEsc, kF1, kEnter, kDelete, kBack, kQ, kE, kTab, kPageUp, kPageDown, kHome, kEnd, kF10,
    kBacktick,   // (` and ~: the console's key, the one above Tab)
    kL,          // (Ctrl+L empties the output)
    kKeys
};

/// What menu_tick gives the console at each tick
struct Input {
    int64_t now_ms = 0;
    bool debug_tools = false;     // the Insert menu's switch (HOS_OOT_CHEATS too): the console needs it, and closes without it
    bool menu_open = false;       // the Insert menu is open: the console does not open, and closes
    const bool* press = nullptr;  // [kKeys] this tick's presses (the focus already tested)
    const bool* held = nullptr;   // [kKeys] keys down now
    bool ctrl = false, shift = false;
    const uint32_t* typed = nullptr;   // what the host's take_text gave: characters and HOS_TEXT_KEY | key (the editing keys)
    int typed_n = 0;
    uint32_t pad_press = 0;       // the pad's inputs pressed this tick, 1 << HOS_PAD_*
    int pad_confirm = HOS_PAD_SOUTH, pad_back = HOS_PAD_EAST, pad_x = HOS_PAD_WEST, pad_y = HOS_PAD_NORTH;   // (the inputs the Switch's A, B, X, Y are bound to)
    bool pad_last = false;        // a controller was the last input
    bool mouse = false;           // the pointer is over the window: x, y in the window image's pixels, the wheel's notches (away from the player positive)
    float x = 0, y = 0;
    uint32_t pressed = 0;         // HOS_MOUSE_* pressed since the last tick
    int wheel = 0;
    const char* history_path = "";   // longshot_console_history.txt; "" none
    const MkwVkHost* host = nullptr;
};

struct Result {
    bool holds = false;        // the console is open or opening: the game gets no input (the host's "a menu is open")
    bool eat = false;          // the menu's own keys of this tick are the console's: Insert, Esc, F1, Home, Enter, F10
    int slide = 0;             // 1: the slide finished opening on this tick, 2: finished closing; slide_ms, slide_ticks: how long it took
    int slide_ms = 0, slide_ticks = 0;
};
/// Once a tick, on the presenting thread: opens and closes the console, takes its text and keys, runs its lines, follows its requests
Result tick(const Input& in);
/// The Debug tab's Console row: the console opens at the next tick
void request_open();
/// Whether the console holds input (open or opening), and wants the keyboard's text: read on other threads too
bool captures_input();

} // namespace mkwvk::console
