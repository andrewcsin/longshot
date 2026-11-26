//! Settings: every setting of every mod, the game's own included, declared, kept and changed through one service
//! (game/DESIGN.md, "Settings").

pub mod decl;
#[cfg(feature = "runtime")]
pub mod options;
#[cfg(feature = "runtime")]
pub mod service;

/// Longshot's own area mods (`game/mods/<area>`): the declarations of the engine's settings, the renderer's and the
/// host's, which the game owns (#2434). Each keeps its own keys.
pub const AREA_MODS: &[&str] =
    &["system/audio", "system/controls", "system/developer", "system/gameplay", "system/graphics", "system/interface"];

/// Whether the area mods' settings are declared to the settings service. Off until the renderer's own rows and its
/// options file go (#2434 step f): until then the renderer keeps the same keys, and declaring both would show each
/// row twice and write each line twice. The loader reads it ([`AREA_MODS`]); the step that removes the renderer's
/// rows turns it on, and takes this switch away.
pub const AREA_SETTINGS_LIVE: bool = false;

/// Whether the loader declares a native mod's settings now: every mod's but an area mod's while
/// [`AREA_SETTINGS_LIVE`] is off.
#[must_use]
pub fn declared_now(mod_id: &str) -> bool {
    AREA_SETTINGS_LIVE || !AREA_MODS.contains(&mod_id)
}

pub use decl::{Codec, Format, NativeUse, Reader, Section, SettingDecl, SettingKind, SettingValue, Store};
#[cfg(feature = "runtime")]
pub use options::OptionsFile;
#[cfg(feature = "runtime")]
pub use service::{
    Keybind, MenuHandle, MenuRow, NotKeybind, Publish, Published, SettingRow, SettingSwitch, Settings, Source,
    value_text,
};
