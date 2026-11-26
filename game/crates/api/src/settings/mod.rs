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

/// Whether the area mods' settings are declared to the settings service, and the game owns the options file (#2434
/// step d). On: the game reads and writes `longshot_options.ini` and hands the renderer and the host a snapshot; the
/// renderer's own rows still draw the menu (their lines handed back to the game) and the game leaves the area mods'
/// rows out of the list it gives the renderer, so no row shows twice. The switch goes with the renderer's rows
/// (#2434 step f).
pub const AREA_SETTINGS_LIVE: bool = true;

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
