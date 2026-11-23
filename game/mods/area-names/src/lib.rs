//! Area names, a system mod: the place a map of the game is, in English (ported from `host/oot_area_names.c`).
//!
//! The game names its maps in its data, with the age, a changed state or Master Quest as a suffix: `_Child`,
//! `_Adult`, `_Alternative` (Kakariko after the fire, Zora's Domain frozen), `_MQ`. The suffixes are taken off and the
//! rest looked up; a few places are named by the age (the market's ruins). The rooms of the bosses and of the fights
//! inside a dungeon are maps of their own (`GohmaStage`): they get the fight's name. The table and its rules are
//! `oot::sysmods::area_names` (this crate kept a copy of them: [`name`] is that one now).
//!
//! **Where it shows.** The C showed these names in one place: the Discord status's `{location}`
//! (`host/discord_rpc.c`'s `activity_now`, `hos_oot_area_name`). That status is the `discord` script system mod
//! now, and it names the place as the player's own game does, in the player's language (`content.read.mapName`),
//! with the map's own name where the game has none. A script cannot reach a native mod (the manifest refuses exports
//! without a runtime), so the English names have no reader in the game until the API lets a native system mod export
//! [`name`] (then Discord's fallback is `system/area-names`'s `name(map)`, as the C's). Until then the mod declares
//! itself, holds nothing and changes nothing; [`name`] is the crate's for Rust callers.

use std::borrow::Cow;

use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};

/// The mod's id.
pub const ID: &str = "system/area-names";

/// The place `map` (the game's own map name, `Sequence_CurrentBanc`: `"KakarikoVillage_Adult"`) is, in English
/// (`"Kakariko Village"`). A map the table does not know is spelt out from its name (`"SomeNewPlace_Child"`:
/// `"Some New Place"`). `None` for an empty map name.
#[must_use]
pub fn name(map: &str) -> Option<String> {
    oot::sysmods::area_names::area_name(map)
}

/// The mod's manifest: no permission, no setting (the names read no game state).
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Area names"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&[]),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Borrowed(&[]),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

/// The Area names mod.
pub struct AreaNames {
    manifest: Manifest,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(AreaNames { manifest: manifest() })
}

impl Mod for AreaNames {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_by_the_table_and_its_suffixes() {
        assert_eq!(name("KokiriForest_Child").as_deref(), Some("Kokiri Forest"));
        assert_eq!(name("Market_Adult").as_deref(), Some("Market Ruins"));
        assert_eq!(name("KakarikoVillage_Adult_Alternative").as_deref(), Some("Kakariko Village"));
        assert_eq!(name("ForestTemple_MQ").as_deref(), Some("Forest Temple (Master Quest)"));
        assert_eq!(name("GohmaStage").as_deref(), Some("Fighting Queen Gohma"));
        assert_eq!(name(""), None);
    }

    #[test]
    fn a_map_not_in_the_table_is_spelt_out() {
        assert_eq!(name("SomeNewPlace_Child").as_deref(), Some("Some New Place"));
        assert_eq!(name("Test_Map").as_deref(), Some("Test Map"));
    }

    #[test]
    fn the_manifest_asks_for_nothing() {
        let m = manifest();
        assert_eq!(m.id, ID);
        assert!(m.permissions.is_empty() && m.settings.is_empty() && m.sites.is_empty());
    }
}
