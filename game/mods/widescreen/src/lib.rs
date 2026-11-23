//! Widescreen UI, a system mod (`system/widescreen`): the game's picture at the screen's shape, the HUD laid out for
//! it, and the menus kept in the middle 16:9 or extended to the screen's edges (ported from `host/oot_wide_sites.c`,
//! `host/hos_wide_ui.c` and the widescreen part of `host/hos_main.c`). Its rows are the Graphics tab's Ultrawide
//! menus, HUD layout and the HUD's Custom placement ([`settings`]).

pub mod hud;
pub mod log;
pub mod names;
pub mod panes;
pub mod picture;
pub mod settings;
pub mod ui;

pub use panes::{GameMem, PaneMem, Scope};
pub use picture::{Picture, set_picture};
pub use ui::{MapMode, Node, Shape, TickIn, TickOut, Ui};
