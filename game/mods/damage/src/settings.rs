//! Damage taken's row (`gpu/vk/menu/debug_tools.cpp`) as a setting: the same key, label, help, choices and place on
//! the Debug tab (after Heart protection), kept in the options file, and the old `HOS_OPT_DAMAGE_TAKEN` number input
//! movies name it by.

use std::borrow::Cow;

use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};
use oot::sysmods::damage::DamageScale;

/// Damage taken's key (`longshot_options.ini`).
pub const DAMAGE_TAKEN: &str = "damage_taken";

/// Damage taken's old option number (`HOS_OPT_DAMAGE_TAKEN`).
pub const DAMAGE_TAKEN_LEGACY: u16 = 55;

/// Heart protection's key, the row this one follows (the cheats mod's).
pub const HEART_PROTECTION: &str = "heart_protection";

/// Damage taken's choices, as the row shows them.
pub const CHOICES: [&str; 4] = ["Half", "Normal", "Double", "Quadruple"];

/// Normal's index: the game's own.
pub const NORMAL: i64 = 1;

/// The scale of the row's value: anything but a choice is Normal.
#[must_use]
pub fn scale(v: i64) -> DamageScale {
    DamageScale::from_choice(i32::try_from(v).unwrap_or(-1))
}

/// The mod's settings: Damage taken.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![SettingDecl {
        key: Cow::Borrowed(DAMAGE_TAKEN),
        kind: SettingKind::Choice { choices: Cow::Borrowed(&CHOICES), hints: Cow::Borrowed(&[]) },
        default: SettingValue::Int(NORMAL),
        label: Cow::Borrowed("Damage taken"),
        help: Cow::Borrowed(
            "How much health Link loses from a hit. Normal is unchanged. Half rounds up to the next quarter heart. Changes \
             apply at once; healing is unchanged. Heart protection takes priority. Debug tools Off makes it Normal until \
             they are on again.",
        ),
        section: Section {
            tab: Cow::Borrowed("debug"),
            heading: Cow::Borrowed("player"),
            order: 20,
            after: Some(Cow::Borrowed(HEART_PROTECTION)),
            before: None,
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(DAMAGE_TAKEN_LEGACY),
        // (shown while the Cheats mod's Debug tools are on, as the C gated it)
        shown_if: Some(Cow::Borrowed("system/cheats:debug_tools")),
        format: Format::PLAIN,
    }]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_row_is_the_menus() {
        let s = settings();
        assert_eq!(s.len(), 1);
        let d = &s[0];
        assert_eq!(d.key, "damage_taken");
        assert_eq!(d.legacy_id, Some(55));
        assert_eq!(d.default, SettingValue::Int(1));
        assert_eq!(d.store, Store::Options);
        assert!(d.preset_exempt);
        assert_eq!(d.section.tab, "debug");
        assert!(d.help.contains("quarter heart. Changes apply at once; healing is unchanged. Heart"));
    }

    #[test]
    fn each_value_and_its_scale() {
        assert_eq!(scale(0), DamageScale::Half);
        assert_eq!(scale(NORMAL), DamageScale::Normal);
        assert_eq!(scale(2), DamageScale::Double);
        assert_eq!(scale(3), DamageScale::Quadruple);
        assert_eq!(scale(4), DamageScale::Normal);
        assert_eq!(scale(i64::MIN), DamageScale::Normal);
    }
}
