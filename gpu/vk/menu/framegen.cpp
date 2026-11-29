// The Insert menu's frame generation and latency rows (#1633): the Graphics tab's section after Resolution and upscaling.
// Frame generation and who makes the frames (NVIDIA DLSS FG, the built-in one, AMD FSR 3.1: vk_framegen.h, vk_dlss.h), the
// game's frame rate cap, and NVIDIA Reflex and AMD Anti-Lag 2 where they run (vk_reflex.h, vk_antilag.h). The parts that ask
// the renderer are fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK: menu_module.h). On the Debug tab, for
// testing and not a player's choice: Frame pacing, when each made frame is shown (vk_framegen.cpp).
#include "menu_module.h"

#include "framegen_rows.h"

#ifndef MENU_LAYOUT_ONLY
#include <atomic>
#include "menu/framegen.h"
#include "vk_antilag.h"
#include "vk_dlss.h"
#include "vk_dlssg.h"
#include "vk_framegen.h"
#include "vk_fsr3fi.h"
#include "vk_reflex.h"
#include "menu/settings_apply.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>

namespace mkwvk {

namespace fgr = framegen_rows;

#ifndef MENU_LAYOUT_ONLY
// (#2704: Anti-Lag 2's choice as the presentation threads read it, vk_antilag.cpp; set from the game's snapshot)
namespace {
std::atomic<int> live_antilag{0};
}

void menu_antilag_changed(int on) { live_antilag.store(on, std::memory_order_relaxed); }
int menu_antilag() { return live_antilag.load(std::memory_order_relaxed); }

/// (longshot) Whether the Frame generation by row offers DLSS FG: where DLSS-G can run in this process as far as is known
/// (vk_dlss.cpp dlss_fg_unavailable). Where it cannot, the row has FSR 3.1 FG (0, the default, and 2 the same) and Built-in
/// FG, and its line at FSR 3.1 FG says why not DLSS FG
bool framegen_by_dlss_offered() { return dlss_fg_unavailable() == FG_SKIP_NONE; }
/// Frame generation by with nothing to choose: RX_VK_DLSS_FG=1 chooses DLSS FG for the run (vk_dlss.cpp dlss_fg_forced)
bool framegen_by_fixed() { return dlss_fg_forced(); }
#endif

namespace {
#ifndef MENU_LAYOUT_ONLY
int fg_last_fixed = 2; // (remembered fixed multiplier across Off/Auto/Fixed mode switches)
std::atomic<int> framegen_target_now{0}; // (synchronized Visual FPS target snapshot for vk_framegen.cpp)
#endif
} // namespace

#ifndef MENU_LAYOUT_ONLY
/// Why frame_generation_multiplier cannot change here now (a text key), nullptr when it can: its row's locked() and the capabilities'
static const char* lock_frame_generation_multiplier() { return fgr::fixed_top(dlss_fg_most()) <= 2 ? "DLSS Frame Generation runs at 2x on this GPU." : nullptr; }
#endif

#ifndef MENU_LAYOUT_ONLY
int menu_framegen_target() { return framegen_target_now.load(std::memory_order_relaxed); }
void sync_framegen_target() { framegen_target_now.store(std::clamp(opts.framegen_target, 0, 4), std::memory_order_relaxed); }
// (#2434: Frame generation from the game's snapshot: Off, Auto, or Fixed at its own multiplier's line)
MENU_SETTINGS(framegen, "frame_generation", "frame_generation_multiplier") {
    const int mode = std::clamp(now.frame_generation, 0, 2);
    const int v = mode < 2 ? mode : std::clamp(now.frame_generation_multiplier, 2, fgr::fixed_top(dlss_fg_most()));
    if (take_setting(opts.framegen, v, 0, 8) && opts.framegen >= 2) fg_last_fixed = opts.framegen;
}
#endif

#ifndef MENU_LAYOUT_ONLY
// (#2434: these rows' values from the game's snapshot; they have no effect of their own, the renderer reads them where it uses them)
MENU_SETTINGS(framegen_rows, "frame_generation_target", "frame_generation_by", "frame_rate_cap", "nvidia_reflex", "amd_anti-lag_2", "frame_pacing") {
    take_setting(opts.framegen_target, now.frame_generation_target, 0, 4);
    framegen_target_now.store(opts.framegen_target, std::memory_order_relaxed);
    take_setting(opts.framegen_by, now.frame_generation_by, 0, 2);
    take_setting(opts.fps_cap, now.frame_rate_cap, -2, 6);   // (-2 45, -1 30, 0 60 ... 6 Uncapped: fps_stats.h)
    take_setting(opts.reflex, now.nvidia_reflex, 0, 2);
    take_setting(opts.antilag, now.amd_anti_lag_2, 0, 1);
    menu_antilag_changed(opts.antilag);
    take_setting(opts.pace, now.frame_pacing, 0, 1);
}
#endif

#ifndef MENU_LAYOUT_ONLY
// (#2434: the locks above, by their keys, for the capabilities' locked list apart from the rows)
MENU_LOCK(lock_frame_generation_multiplier, "frame_generation_multiplier")
#endif

} // namespace mkwvk
