// The New Game+ module's (gpu/vk/menu/ngplus.cpp, #1633) that the rest of the menu uses (vk_menu.cpp): the game side's
// reports (gpu/vk/oot_ngplus.h, menu_option_set), the Record row's press for the host (menu_take_ngplus_action), and the
// lock that keeps the New Game+ row On (set_row, ngplus_sync).
#pragma once

#include <atomic>

namespace mkwvk {
extern std::atomic<int> ngplus_cycle, ngplus_active, ngplus_run, ngplus_best, ngplus_result, ngplus_action;
extern std::atomic<int> ngplus_split, ngplus_split_time, ngplus_split_best;   // (the run's latest dungeon split)
extern std::atomic<int> ngplus_locked;   // (this save is New Game+, for good: the row stays On)
bool ngplus_is_locked();
} // namespace mkwvk
