// The DLSS 5 module's (gpu/vk/menu/dlss5.cpp) that the rest of the menu uses (vk_menu.cpp menu_init): the renderer told what
// its rows hold, and the Longshot preset's values (tests/test_dlss5_menu.py).
#pragma once

namespace mkwvk {
/// The DLSS 5 rows' values to the renderer (vk_dlss.h dlss_nr_publish), with RX_VK_DLSS_NR_DEBUG's view for this run
void dlss5_publish();
/// The Longshot preset: the Bloodborne PC port's DLSS 5 settings (its bbport_settings.h), Off. A row moved by hand from one of
/// these makes the DLSS 5 preset row say Custom
struct Dlss5Preset {
    int resolution = 100, detail = 154, colour = 113, style = 2, strengths = 1, intensity = 158, local_structure = 100,
        local_tone = 90, skin = 24, auto_mask = 1, highlight = 20;
};
inline constexpr Dlss5Preset kDlss5Longshot{};
} // namespace mkwvk
