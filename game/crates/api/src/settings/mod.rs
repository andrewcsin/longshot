//! Settings: every setting of every mod, the game's own included, declared, kept and changed through one service
//! (game/DESIGN.md, "Settings").

pub mod decl;
pub mod options;
pub mod service;

pub use decl::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};
pub use options::OptionsFile;
pub use service::{
    Keybind, MenuHandle, MenuLayout, MenuRow, NotKeybind, Publish, Published, SettingRow, SettingSwitch, Settings,
    Source,
};
