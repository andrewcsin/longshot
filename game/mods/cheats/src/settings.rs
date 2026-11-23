//! The Debug tab's cheat rows as settings, for the mod's manifest: Heart protection, No-clip flight, Free camera and
//! Movement speed (`gpu/vk/vk_menu.cpp`'s debug tools 0, 1, 7 and 11), shown while Debug tools is on. Their labels
//! and help are the menu's. Their keys are the lines the menu's `ini_key` gives them today (made from the label: they
//! have no `.key` of their own), and each keeps its old `HOS_OPT_CHEAT_*` number for input movies recorded before.
//!
//! The fifth id, `HOS_OPT_CHEAT_ACTION` (34), is no row: it carries one action at a time (mark, return, set the
//! clock, a pouch change, an age switch, a teleport, an inventory edit) from the Debug tab's buttons and from the
//! control bridge's `!cheat <n>`. [`action_setting`] declares it apart, for the decision of whether it is a setting
//! at all.

use std::borrow::Cow;

use api::settings::{Section, SettingDecl, SettingKind, SettingValue, Store};

/// The Debug tools row's key: the cheat rows are shown while it is on.
pub const DEBUG_TOOLS: &str = "debug_tools";

/// Heart protection's key.
pub const HEART_PROTECTION: &str = "heart_protection";
/// No-clip flight's key.
pub const NO_CLIP_FLIGHT: &str = "no-clip_flight";
/// Free camera's key.
pub const FREE_CAMERA: &str = "free_camera";
/// Movement speed's key.
pub const MOVEMENT_SPEED: &str = "movement_speed";
/// The cheat action's key (no row: [`action_setting`]).
pub const CHEAT_ACTION: &str = "cheat_action";

/// The old option numbers (`gpu/vk/vk_api.h`'s `HOS_OPT_CHEAT_*`).
pub mod legacy {
    /// `HOS_OPT_CHEAT_HEARTS`.
    pub const HEARTS: u16 = 32;
    /// `HOS_OPT_CHEAT_FLIGHT`.
    pub const FLIGHT: u16 = 33;
    /// `HOS_OPT_CHEAT_ACTION`.
    pub const ACTION: u16 = 34;
    /// `HOS_OPT_CHEAT_CAMERA`.
    pub const CAMERA: u16 = 35;
    /// `HOS_OPT_CHEAT_SPEED`.
    pub const SPEED: u16 = 36;
}

/// Movement speed's choices, as the row shows them.
pub const SPEED_CHOICES: [&str; 5] = ["1x", "1.25x", "1.5x", "2x", "3x"];

/// Movement speed's choices in percent of Link's own speed, as the game side reads them.
pub const SPEED_PERCENT: [u16; 5] = [100, 125, 150, 200, 300];

/// The percent of Movement speed's choice `choice` (clamped to the choices, as the menu read it).
#[must_use]
pub fn speed_percent(choice: i64) -> u16 {
    let last = SPEED_PERCENT.len() - 1;
    SPEED_PERCENT[usize::try_from(choice).map_or(0, |c| c.min(last))]
}

const fn section(heading: &'static str, order: i32) -> Section {
    Section { tab: Cow::Borrowed("debug"), heading: Cow::Borrowed(heading), order, after: None, before: None }
}

const fn row(
    key: &'static str,
    kind: SettingKind,
    default: SettingValue,
    label: &'static str,
    help: &'static str,
    section: Section,
    legacy_id: u16,
) -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(key),
        kind,
        default,
        label: Cow::Borrowed(label),
        help: Cow::Borrowed(help),
        section,
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(legacy_id),
        shown_if: Some(Cow::Borrowed(DEBUG_TOOLS)),
    }
}

/// The cheat rows' settings, in the Debug tab's order (its Player group, then Camera & world).
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        row(
            HEART_PROTECTION,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "Heart protection",
            "Protects Link's hearts. Hits can still knock him back.",
            section("player", 0),
            legacy::HEARTS,
        ),
        row(
            NO_CLIP_FLIGHT,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "No-clip flight",
            "Enable double-tap Jump for takeoff and landing. Hold Jump to climb or L to descend.",
            section("player", 30),
            legacy::FLIGHT,
        ),
        row(
            MOVEMENT_SPEED,
            SettingKind::Choice { choices: Cow::Borrowed(&SPEED_CHOICES), hints: Cow::Borrowed(&[]) },
            SettingValue::Int(0),
            "Movement speed",
            "How fast Link walks, runs and swims, as a multiple of his own speed. Choose with Left or Right.",
            section("player", 40),
            legacy::SPEED,
        ),
        row(
            FREE_CAMERA,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "Free camera",
            "Move and look with your usual controls. Page Up / Page Down or R / L changes height.",
            section("camera_world", 0),
            legacy::CAMERA,
        ),
    ]
}

/// The cheat action (`HOS_OPT_CHEAT_ACTION`, 34) as a setting: a number, 0 for none, taken once by the game side.
/// Not in [`settings`]: it has no row, and it should not be kept in the options file.
#[must_use]
pub fn action_setting() -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(CHEAT_ACTION),
        kind: SettingKind::Slider { lo: 0, hi: i64::from(i32::MAX), step: 1 },
        default: SettingValue::Int(0),
        label: Cow::Borrowed("Cheat action"),
        help: Cow::Borrowed(""),
        section: section("", 0),
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(legacy::ACTION),
        shown_if: None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_rows_keys_and_numbers() {
        let keys: Vec<(String, Option<u16>)> =
            settings().into_iter().map(|s| (s.key.into_owned(), s.legacy_id)).collect();
        assert_eq!(
            keys,
            [
                ("heart_protection".to_owned(), Some(32)),
                ("no-clip_flight".to_owned(), Some(33)),
                ("movement_speed".to_owned(), Some(36)),
                ("free_camera".to_owned(), Some(35)),
            ]
        );
        assert_eq!(action_setting().legacy_id, Some(34));
    }

    #[test]
    fn each_key_is_its_label_as_the_menu_made_it() {
        for s in settings() {
            let made: String = s.label.chars().map(|c| if c == ' ' { '_' } else { c.to_ascii_lowercase() }).collect();
            assert_eq!(made, s.key);
            assert_eq!(s.store, Store::Options);
            assert_eq!(s.shown_if.as_deref(), Some(DEBUG_TOOLS));
        }
    }

    #[test]
    fn speed_in_percent() {
        assert_eq!(speed_percent(0), 100);
        assert_eq!(speed_percent(3), 200);
        assert_eq!(speed_percent(9), 300);
        assert_eq!(speed_percent(-1), 100);
    }
}
