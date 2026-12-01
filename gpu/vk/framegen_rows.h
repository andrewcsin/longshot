/* The Frame generation multiplier's top (settings/framegen.cpp: its lock and its value from the game's snapshot): 2x..8x,
   capped by dlss_fg_most(), and Auto's multiplier by NVIDIA DLSS Frame Generation. No Vulkan, no drawing:
   tests/test_menu_stepped_sliders.py and tests/test_framegen_auto_dlss.py check them. */
#pragma once

#include <algorithm>

namespace mkwvk::framegen_rows {

/// Effective top fixed multiplier: 8x normally, or dlss_most + 1 (clamped to [2, 8]) while DLSS FG caps it.
inline int fixed_top(int dlss_most) {
    if (dlss_most <= 0) return 8;
    return std::clamp(dlss_most + 1, 2, 8);
}

/// Frame generation's Auto by NVIDIA DLSS Frame Generation (vk_framegen.cpp framegen_auto_dlss_update): the fixed multiplier
/// Auto runs DLSS-G at. refresh_mhz: the display's (0 or less: not known, counted as 60 Hz, as Auto's own counts it);
/// cap_fps: the game's frame rate cap (0: Uncapped); dlss_most: what DLSS-G makes at most between two of the game's frames
/// (vk_dlss.h dlss_fg_most; 0: DLSS FG does not make them here). 0: not DLSS FG's; 1: DLSS FG's 2x does not fit this display
/// at this cap (the renderer's own Auto then); else the highest multiplier from 2 to dlss_most + 1 whose frames the display
/// shows: cap x M at most the refresh x 1.005, the slack taking a /1.001 mode (119.88 Hz) as its round rate. 2x from 120 Hz
/// at 60, 3x from 180 Hz, 4x from 240 Hz. Uncapped: 2x from 120 Hz
inline int auto_dlss_multiplier(int refresh_mhz, int cap_fps, int dlss_most) {
    if (dlss_most <= 0) return 0;
    const long long shown = (long long)(refresh_mhz > 0 ? refresh_mhz : 60000) * 1005;   // (the refresh x 1.005, in millionths of Hz)
    const long long m = cap_fps > 0 ? shown / ((long long)cap_fps * 1000000) : shown >= 120LL * 1000000 ? 2 : 1;
    return (int)std::clamp<long long>(m, 1, dlss_most + 1);
}

/// Auto's multiplier by DLSS FG as it is taken (vk_framegen.cpp auto_dlss_settled): the rule's value (auto_dlss_multiplier)
/// once it has held for hold_ms, so a refresh that comes and goes (a window across two displays, a mode change) does not make
/// the sets and the swapchain again each time. At once from none (-1: Auto just chosen) or from 0 (NGX's first answer, DLSS
/// FG just chosen), and to 0 (NGX gave up, another maker chosen). A candidate of -1 (not Auto) leaves it at none. pending:
/// the new value waiting, since since_ms
struct AutoSettle {
    int value = -1, pending = -1;
    long long since_ms = 0;
};
inline int auto_settle(AutoSettle& s, int candidate, long long now_ms, long long hold_ms = 2000) {
    if (candidate < 0) {
        s = AutoSettle{};
    } else if (candidate == s.value) {
        s.pending = -1;
    } else if (s.value <= 0 || candidate == 0) {
        s.value = candidate, s.pending = -1;
    } else if (candidate != s.pending) {   // (a new value: its hold starts now)
        s.pending = candidate, s.since_ms = now_ms;
    } else if (now_ms - s.since_ms >= hold_ms) {
        s.value = candidate, s.pending = -1;
    }
    return s.value;
}

/// Step the Frame generation by row across the choices offered on this PC (wrapping).
/// 0 = DLSS FG where offered, else FSR 4 FG where offered, else FSR 3.1 FG;
/// 1 = Built-in FG; 2 = FSR 3.1 FG (when DLSS FG or FSR 4 FG owns 0); 3 = FSR 4 FG (when both DLSS FG and FSR 4 FG are offered).
inline int step_by(int cur, int dir, bool dlss_offered, bool fsr4_offered) {
    int choices[4];
    int n = 0;
    choices[n++] = 0;
    choices[n++] = 1;
    if (dlss_offered || fsr4_offered) choices[n++] = 2;
    if (dlss_offered && fsr4_offered) choices[n++] = 3;
    const int norm = (!(dlss_offered || fsr4_offered) && cur == 2) ? 0
                   : (!(dlss_offered && fsr4_offered) && cur == 3) ? 0
                   : cur;
    int idx = 0;
    for (int i = 0; i < n; i++)
        if (choices[i] == norm) {
            idx = i;
            break;
        }
    return choices[(idx + (dir > 0 ? 1 : dir < 0 ? n - 1 : 0)) % n];
}

} // namespace mkwvk::framegen_rows
