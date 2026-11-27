//! Developer, a system mod: the declarations of the engine's developer settings, its `mod.toml`'s `settings` (#2434, l6s).
//!
//! The game owns every setting, the renderer's and the host's too (game/DESIGN.md, "Settings"): declared here with
//! their keys in `longshot_options.ini` exactly as players' files hold them (`tests/test_menu_ini_keys.py`'s FROZEN),
//! their values kept by the settings service, and read natively through the generated snapshot (`"abi"`:
//! `game/settings_abi.h`'s `LsSettings`, made by `schema-gen`). The mod has no code of its own: its settings' effects
//! are the renderer's and the host's, which read the snapshot.
//!
//! The game owns these settings and the options file (#2434 step d, [`api::settings::AREA_SETTINGS_LIVE`]); until the
//! menu mod lays them out (step e) the renderer's own rows still draw them and hand their lines back to the game.

use api::mods::{Mod, ModCx, ModError};

/// The mod's id.
pub const ID: &str = "system/developer";

/// Developer: declarations alone.
#[derive(Debug, Default)]
pub struct Area;

impl Mod for Area {
    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        Ok(())
    }
}

api::native_mod!(Area);

#[cfg(test)]
mod tests {
    #[test]
    fn its_settings_are_kept_in_the_options_file_or_for_the_run() {
        let m = super::manifest();
        assert_eq!(m.id, super::ID);
        assert!(!m.settings.is_empty());
        for s in m.settings.iter() {
            assert!(
                matches!(s.store, api::settings::Store::Options | api::settings::Store::Run)
                    || matches!(s.kind, api::settings::SettingKind::Button),
                "{}",
                s.key
            );
        }
    }
}
