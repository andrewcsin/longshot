// (longshot) UI2's renderer (a spike behind LONGSHOT_UI2; game/DESIGN.md "The mods' UI in Rust"): each present the input
// handed to the game side's UI thread (MkwVkHost.ui2_present, version 63) and the newest frame it finished drawn over the
// game, under the old mods' UI and the Insert menu, through ImGui's draw list: its changed atlas pages and new images
// uploaded as ImGui textures, its batches drawn as ImGui's rounded rects, images and triangles. The draw list is a contract
// (gpu/vk/ui2_draw.h; docs/dev/reference/ui2-draw-list.md) a drawer of the renderer's own takes later. With the switch off
// nothing here runs past one load of a flag a present.
#pragma once

#include <cstdint>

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
/// A UI2 window has the focus and leaves the game no input: the game gets none (as modui_captures_input). Any thread
bool ui2_captures_input();
/// A UI2 window has the focus: the mouse stays let go. The thread that presents
bool ui2_window_focused();
/// A UI2 text field is typed into: the menu leaves MkwVkHost.take_text to it
bool ui2_owns_text();

}  // namespace mkwvk
