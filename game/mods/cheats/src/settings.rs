//! The Debug tab's rows as settings, for the mod's manifest: the Debug tools switch (`gpu/vk/menu/debug_tools.cpp`)
//! and the cheat rows under it, Heart protection, No-clip flight, Free camera and Movement speed
//! (`gpu/vk/vk_menu.cpp`'s debug tools 0, 1, 7 and 11), shown while Debug tools is on. Their labels and help are the
//! menu's.
//!
//! **Debug tools** keeps its key (`debug_tools`, in `tests/test_menu_ini_keys.py`'s FROZEN): the menu saved it, so it
//! is still kept in the options file. It had no option number.
//!
//! **The cheat rows** were never saved: the menu's table gave them no value to write (`Row::value` null), so each run
//! began with them off. They keep that: their keys are the lines the menu's `ini_key` would give them (made from the
//! label: they have no `.key` of their own, and none is in FROZEN), kept for the run alone (`Store::Run`: the default at
//! each start; [`per_run`] lists them). Each keeps its old
//! `HOS_OPT_CHEAT_*` number for input movies recorded before.
//!
//! The fifth number, `HOS_OPT_CHEAT_ACTION` (34), is no row and no setting: it carries one action at a time (mark,
//! return, set the clock, a pouch change, an age switch, a teleport, an inventory edit). It is the command
//! [`crate::command::CHEAT_ACTION`].

use std::borrow::Cow;

use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// The Debug tools row's key: the cheat rows are shown, and work, while it is on.
pub const DEBUG_TOOLS: &str = "debug_tools";

/// Heart protection's key.
pub const HEART_PROTECTION: &str = "heart_protection";
/// No-clip flight's key.
pub const NO_CLIP_FLIGHT: &str = "no-clip_flight";
/// Free camera's key.
pub const FREE_CAMERA: &str = "free_camera";
/// Movement speed's key.
pub const MOVEMENT_SPEED: &str = "movement_speed";

/// The cheat rows, which hold only for the run.
pub const PER_RUN: [&str; 4] = [HEART_PROTECTION, NO_CLIP_FLIGHT, MOVEMENT_SPEED, FREE_CAMERA];

/// The old option numbers (`gpu/vk/vk_api.h`'s `HOS_OPT_CHEAT_*`).
pub mod legacy {
    /// `HOS_OPT_CHEAT_HEARTS`.
    pub const HEARTS: u16 = 32;
    /// `HOS_OPT_CHEAT_FLIGHT`.
    pub const FLIGHT: u16 = 33;
    /// `HOS_OPT_CHEAT_ACTION`: a command now ([`crate::command`]).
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

/// Whether `key` is one of the cheat rows that hold only for the run.
#[must_use]
pub fn per_run(key: &str) -> bool {
    PER_RUN.contains(&key)
}

const fn section(after: &'static str, order: i32) -> Section {
    Section {
        tab: Cow::Borrowed("debug"),
        heading: Cow::Borrowed(""),
        order,
        after: Some(Cow::Borrowed(after)),
        before: None,
    }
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
        // (never saved, as the menu never saved them)
        store: Store::Run,
        legacy_id: Some(legacy_id),
        shown_if: Some(Cow::Borrowed(DEBUG_TOOLS)),
        format: Format::PLAIN,
    }
}

/// The Debug tools row, as `gpu/vk/menu/debug_tools.cpp` had it (first on the Debug tab).
#[must_use]
pub fn debug_tools() -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(DEBUG_TOOLS),
        kind: SettingKind::Toggle,
        default: SettingValue::Bool(false),
        label: Cow::Borrowed("Debug tools"),
        help: Cow::Borrowed(
            "Testing tools: no-clip flight, a free camera, teleport, Link's age, the inventory, the clock, heart protection \
             and movement speed. Off puts flight, the free camera and heart protection away and Link back to his own speed \
             and damage.",
        ),
        section: Section {
            tab: Cow::Borrowed("debug"),
            heading: Cow::Borrowed(""),
            order: i32::MIN,
            after: None,
            before: None,
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: None,
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// The mod's settings: Debug tools, then the cheat rows in the Debug tab's order (its Player group, then Camera &
/// world).
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        debug_tools(),
        row(
            HEART_PROTECTION,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "Heart protection",
            "Protects Link's hearts. Hits can still knock him back.",
            section(DEBUG_TOOLS, 0),
            legacy::HEARTS,
        ),
        row(
            NO_CLIP_FLIGHT,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "No-clip flight",
            "Enable double-tap Jump for takeoff and landing. Hold Jump to climb or L to descend.",
            section(DEBUG_TOOLS, 10),
            legacy::FLIGHT,
        ),
        row(
            MOVEMENT_SPEED,
            SettingKind::Choice { choices: Cow::Borrowed(&SPEED_CHOICES), hints: Cow::Borrowed(&[]) },
            SettingValue::Int(0),
            "Movement speed",
            "How fast Link walks, runs and swims, as a multiple of his own speed. Choose with Left or Right.",
            section(DEBUG_TOOLS, 110),
            legacy::SPEED,
        ),
        row(
            FREE_CAMERA,
            SettingKind::Toggle,
            SettingValue::Bool(false),
            "Free camera",
            "Move and look with your usual controls. Page Up / Page Down or R / L changes height.",
            section(DEBUG_TOOLS, 70),
            legacy::CAMERA,
        ),
    ]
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
                ("debug_tools".to_owned(), None),
                ("heart_protection".to_owned(), Some(32)),
                ("no-clip_flight".to_owned(), Some(33)),
                ("movement_speed".to_owned(), Some(36)),
                ("free_camera".to_owned(), Some(35)),
            ]
        );
        assert!(
            settings().iter().all(|s| s.legacy_id != Some(legacy::ACTION)),
            "the cheat action is a command, not a setting"
        );
    }

    #[test]
    fn each_cheat_rows_key_is_its_label_as_the_menu_made_it() {
        for s in settings().into_iter().filter(|s| per_run(&s.key)) {
            let made: String = s.label.chars().map(|c| if c == ' ' { '_' } else { c.to_ascii_lowercase() }).collect();
            assert_eq!(made, s.key);
            assert_eq!(s.store, Store::Run, "never saved, as the menu never saved them");
            assert_eq!(s.shown_if.as_deref(), Some(DEBUG_TOOLS));
        }
        assert!(!per_run(DEBUG_TOOLS), "Debug tools was saved by the menu: it is kept");
    }

    #[test]
    fn speed_in_percent() {
        assert_eq!(speed_percent(0), 100);
        assert_eq!(speed_percent(3), 200);
        assert_eq!(speed_percent(9), 300);
        assert_eq!(speed_percent(-1), 100);
    }
}
