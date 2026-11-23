//! Settings: every setting of every mod, the game's own included, declared, kept and changed through one service
//! (game/DESIGN.md, "Settings").

pub mod decl;
pub mod options;
pub mod service;

pub use decl::{Section, SettingDecl, SettingKind, SettingValue, Store};
pub use options::OptionsFile;
pub use service::{MenuHandle, MenuLayout, MenuRow, Publish, Published, SettingRow, Settings, Source};
