//! Field of view's row (`gpu/vk/menu/gameplay.cpp`) as a setting, declared in the mod's `mod.json`: the same key,
//! label, help, range and place on the Gameplay tab, kept in the options file, and the old `HOS_OPT_FOV` number (51)
//! input movies name it by. Here: its key and how the site takes its value.

/// Field of view's key (`longshot_options.ini`).
pub const FIELD_OF_VIEW: &str = "field_of_view";

/// The game's own angle, in percent.
pub const ORIGINAL: i64 = 100;

/// The setting's value as the site takes it: one that does not fit an `i32` is -1, outside the range, so the game's.
#[must_use]
pub fn percent(v: i64) -> i32 {
    i32::try_from(v).unwrap_or(-1)
}

#[cfg(test)]
mod tests {
    use super::*;
    use api::settings::{SettingKind, SettingValue, Store};

    #[test]
    fn the_row_is_the_menus() {
        let m = crate::manifest();
        let s = &m.settings;
        assert_eq!(s.len(), 1);
        let d = &s[0];
        assert_eq!(d.key, "field_of_view");
        assert_eq!(d.legacy_id, Some(51));
        assert_eq!(d.default, SettingValue::Int(100));
        assert_eq!(d.kind, SettingKind::Slider { lo: 50, hi: 150, step: 5 });
        assert_eq!(d.store, Store::Options);
        assert!(d.preset_exempt);
        assert_eq!(d.format.text("100", true), "100% (original)", "the default reads as the menu showed it");
        assert_eq!(d.format.text("120", false), "120%");
        assert!(d.help.contains("100% is the original view. Higher"), "one space where the C's two strings meet");
    }

    #[test]
    fn a_value_that_does_not_fit_is_the_games() {
        assert_eq!(percent(120), 120);
        assert_eq!(percent(i64::MIN), -1);
        assert_eq!(oot::sysmods::fov::percent(percent(i64::MAX)), 100);
    }
}
