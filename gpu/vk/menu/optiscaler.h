// (longshot) What vk_menu.cpp asks of the OptiScaler module (menu/optiscaler.cpp)
#pragma once

namespace mkwvk {
/// Once a frame from menu_tick, after the keys are read: Esc closes OptiScaler's menu. While that menu is open OptiScaler
/// takes the game's key presses (its window procedure swallows WM_KEYDOWN) but not the keys' state, so an Esc that is held
/// down (esc_down, GetAsyncKeyState) and whose press does not reach the window within 80 ms, held or not by then
/// (esc_pressed, the host's queue), is one OptiScaler's menu took: the module posts OptiScaler's menu key to the window,
/// where OptiScaler's hook closes its menu (SendInput would not do: OptiScaler 0.9.5 drops the game's while its menu is
/// open). Only while OptiScaler is in the game, the window has the focus, and the keyboard policy lets Esc count
/// (esc_counts: else no press would come whatever)
void optiscaler_keys_tick(bool esc_down, bool esc_pressed, bool esc_counts, bool focused);
}  // namespace mkwvk
