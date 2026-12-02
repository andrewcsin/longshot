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
/// Whether vk is OptiScaler's menu key while OptiScaler is in the game: the one its OptiScaler.ini has, or the one it
/// started with when the Controls row changed it since (OptiScaler's until the game starts again). The Controls page binds
/// neither to a game control: OptiScaler's key comes first, and is freed by choosing another in its own row
bool optiscaler_key_reserved(int vk);
/// Once a frame from menu_tick, after optiscaler_keys_tick. While this menu is open (menu_open), OptiScaler's menu key is kept
/// from OptiScaler, so its menu never opens over this one. Pressed here, anywhere but the Controls page (controls_page: no
/// control can be bound to it there, optiscaler_key_reserved) and the restart question (asking), it closes this menu as
/// Open OptiScaler does; OptiScaler's menu opens once this menu has closed and the key is let go. With the restart
/// question, it waits for the answer: Later opens it, Restart now does not (menu_restarting), nor does going back to this
/// menu. Only with the window focused (focused), OptiScaler in the game and its key not one of Longshot's. Windows only
void optiscaler_menu_tick(bool menu_open, bool controls_page, bool asking, bool focused);
}  // namespace mkwvk
