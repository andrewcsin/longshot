//! The layout of the game's screen fade: the UI layout its flows' `EventEventFadeOut` / `EventEventFadeIn` steps play
//! (build e0f3ccfa; `crate::call::fade` uses it, its functions named locations `fade.*`).

use crate::mem::Field;

/// The fade layout's hash, its name in the UI manager's lookup.
pub const FADE_HASH: u64 = 0xf745_0aa2;
/// Of the layout's vtable: its open (the screen goes to the colour; mode 1 played, 3 at once).
pub const VT_OPEN: u64 = 0x28;
/// ... its close (the screen comes back; mode -1 played, -4 at once).
pub const VT_CLOSE: u64 = 0x30;
/// Of the layout: its state byte, 0 never shown or closed at once, 1 opening, 2 shown, 3 closing (as seen in game).
pub const STATE: Field<u8> = Field::new(0x1a6);
