// (longshot) UI2's renderer (game/DESIGN.md "The mods' UI in Rust"): each present the input
// handed to the game side's UI thread (MkwVkHost.ui2_present, version 63) and the newest frame it finished drawn over the
// game, under the old mods' UI and the Insert menu, through ImGui's draw list: its changed atlas pages and new images
// uploaded as ImGui textures, its batches drawn as ImGui's rounded rects, images and triangles. The draw list is a contract
// (gpu/vk/ui2_draw.h; docs/dev/reference/ui2-draw-list.md) a drawer of the renderer's own takes later. With the switch off
// nothing here runs past one load of a flag a present.
#pragma once

#include <cstdint>
#include <string>

#include "vk_internal.h"

struct ImDrawList;   // (imgui.h not included here: vk_ui.h defines IMGUI_DEFINE_MATH_OPERATORS before it)

namespace mkwvk {

/// Once a present, on the thread that presents, after modui_tick (its window's keys first) and before the menu reads its
/// own (menu_tick): this present's input gathered and handed over, and the newest frame taken (the host's until the next
/// call)
void ui2_tick();
/// Whether the frame taken has anything to draw (menu_record makes an ImGui frame for it)
bool ui2_shown();
/// The frame taken drawn into dl (the overlays' ImGui frame, menu_record: over the game, under the old mods' UI and the
/// menu), its textures' changes taken first. Call it every present the frame was taken, so no change is missed
void ui2_draw(ImDrawList* dl);
/// Headless: the size the shots are drawn at (menu_record_image), which the UI is laid out for from the next tick
void ui2_shot_size(uint32_t w, uint32_t h);
/// The Insert menu's draw: the page it hosts, mod's settings page (surface 1) or debug page (2) laid into rect (pixels:
/// left, top, right, bottom), handed to the UI at the next tick with the menu's input once it shows; bar (or nullptr) the
/// menu's banner, where the page's top Tabs' titles go (ui2_draw_hosted_bar). Asked each draw
void ui2_host(const float rect[4], const float bar[4], const char* mod, uint32_t surface);
/// Actions (MKW_UI2_NAV_*) for the hosted page at the next tick, beside what the UI takes itself: the menu's script's
void ui2_host_nav(uint32_t nav);
/// What the hosted page asked since the last call (MKW_UI2_OUT_BACK, MKW_UI2_OUT_CLOSE): the menu goes back or closes
uint32_t ui2_take_host_asks();
/// The focused control's name and help (the hosted page's: the menu's help box), as of the last present
const std::string& ui2_help_label();
const std::string& ui2_help_text();
/// The frame taken has the page the renderer hosts (the Insert menu's body: ui2_host)
bool ui2_hosted();
/// That page's batches drawn into dl (the menu's frame, where it asked for it)
void ui2_draw_hosted(ImDrawList* dl);
/// A mod's debug page in play, the menu closed (its key): opened, or closed when it is the one open. UI2 hosts it in the
/// middle of the picture with the input; Back or its "@close" control closes it
void ui2_debug_toggle(const char* mod);
/// Likewise, opened (the Mods tab's Open debug page line, as the menu closes)
void ui2_debug_open(const char* mod);
/// The page's top Tabs' titles drawn into dl, in the banner ui2_host gave (after the page, unclipped); false: none
bool ui2_draw_hosted_bar(ImDrawList* dl);
/// A UI2 window has the focus and leaves the game no input: the game gets none (as modui_captures_input). Any thread
bool ui2_captures_input();
/// A UI2 window has the focus: the mouse stays let go. The thread that presents
bool ui2_window_focused();
/// A UI2 text field is typed into: the menu leaves MkwVkHost.take_text to it
bool ui2_owns_text();

}  // namespace mkwvk
