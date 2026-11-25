//! Settings: every setting of every mod, the game's own included, declared, kept and changed through one service
//! (game/DESIGN.md, "Settings").

pub mod decl;
#[cfg(feature = "runtime")]
pub mod options;
#[cfg(feature = "runtime")]
pub mod service;

pub use decl::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};
#[cfg(feature = "runtime")]
pub use options::OptionsFile;
#[cfg(feature = "runtime")]
pub use service::{
    Keybind, MenuHandle, MenuRow, NotKeybind, Publish, Published, SettingRow, SettingSwitch, Settings, Source,
    value_text,
};
