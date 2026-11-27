// (longshot) Local achievements UI: unlock toast overlay and Insert menu viewer page (vk_achievements.cpp).
#pragma once

#include "vk_api.h"
#include "vk_menu_hit.h"
#include "vk_ui.h"

namespace mkwvk {

/// Polls host->achievement_poll_toast() and advances the active toast animation timer.
void achievements_tick(const MkwVkHost* host, int64_t now_ns);

/// True while a toast notification is actively animating on screen (menu_record stays idle otherwise).
bool achievements_toast_active();

/// Draws the currently active achievement unlock toast over the frame.
void achievements_draw_toast(ui::Ctx& c, int64_t now_ns);

/// Resets page filter/scroll state when entering the Achievements menu page.
void achievements_page_reset();

/// Clears queued and active unlock toasts and resets page selection (after an achievement reset).
void achievements_clear_toasts();

/// Draws the Achievements page (summary, category filter, scrollable list, and detail box) inside the Insert menu.
void achievements_draw_page(ui::Ctx& c, const MkwVkHost* host, menu_hit::Map& hits, float cx0, float cx1, float hx0, float hx1,
                            bool narrow, float hh, float ease_step);

/// Handles keyboard/gamepad/mouse input on the Achievements page. Returns true if the menu state changed.
bool achievements_page_input(const MkwVkHost* host, bool up, bool down, bool left, bool right, int wheel, const menu_hit::Hit& hit,
                             bool mouse_moved, bool mouse_pressed);

} // namespace mkwvk
