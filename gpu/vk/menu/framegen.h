// The frame generation module's (gpu/vk/menu/framegen.cpp, #1633) that the rest of the menu uses (vk_menu.cpp).
#pragma once

namespace mkwvk {
/// Whether the Frame generation by row offers DLSS FG (where it cannot, 0 and 2 are FSR 3.1 FG: set_row)
bool framegen_by_dlss_offered();
/// Frame generation by with nothing to choose: RX_VK_DLSS_FG=1 chooses DLSS FG for the run (row_fixed)
bool framegen_by_fixed();
/// Syncs the renderer's atomic Visual FPS target snapshot from opts.framegen_target (menu_init)
void sync_framegen_target();
} // namespace mkwvk
