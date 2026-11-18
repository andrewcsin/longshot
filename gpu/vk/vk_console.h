// (longshot) The developer console in the game: a Quake-style drop-down over the picture while Debug tools is on (design:
// reports/DevConsole.md, section 5; docs/console.md has the commands). Drawn with Dear ImGui in the menu's pass (vk_menu.cpp's
// menu_record and menu_record_image call draw), in a monospace face. The model is gpu/vk/console_ui.h, the geometry
// console_layout.h, the draw calls console_draw.h; this file draws them with ImGui and, in its input half, reads the keys.
#pragma once

#include <cstdint>

#include "vk_ui.h"

namespace mkwvk::console {

/// What the menu tells the console at each drawing
struct Frame {
    bool pad = false;            // a controller was the last input (the picker, at least Half high)
    int height = 1;              // con_height: 0 Third, 1 Half, 2 Full
    int notify = 2;              // con_notifytime: 0 Off, 1 3 s, 2 5 s, 3 8 s
    unsigned room = 0;           // CON_ROOM_*: whether the badge says world commands are off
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

} // namespace mkwvk::console
