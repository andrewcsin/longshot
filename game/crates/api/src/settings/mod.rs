//! Settings: every setting of every mod, the game's own included, declared, kept and changed through one service
//! (game/DESIGN.md, "Settings").

pub mod decl;
pub mod options;

pub use decl::{Section, SettingDecl, SettingKind, SettingValue, Store};
