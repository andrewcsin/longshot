//! The Controls tab's rows this mod owns, as settings: Sprint (`gpu/vk/menu/sprint.cpp`), Walk mode and Walk speed
//! (`gpu/vk/menu/walk.cpp`). Keys, labels, help, choices and ranges are the rows' own; each keeps its old
//! `HOS_OPT_*` number for input movies recorded before.
//!
//! Sprint's Toggle is no row of the Insert menu: it is the Controls page's Toggle cell (the options file's
//! `toggle_sprint` line, `HOS_OPT_SPRINT_TOGGLE` 98), drawn and kept with the bindings by the renderer and the host.
//! The host hands it to the sprint with each read of the controllers ([`crate::InputRead::toggle`]).

use std::borrow::Cow;

use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// Sprint's key (the Controls tab's Sprint row).
pub const SPRINT: &str = "sprint";
/// Walk mode's key.
pub const WALK_MODE: &str = "walk_mode";
/// Walk speed's key.
pub const WALK_SPEED: &str = "walk_speed";

/// The old option numbers (`gpu/vk/vk_api.h`'s `HOS_OPT_*`).
pub mod legacy {
    /// `HOS_OPT_SPRINT`.
    pub const SPRINT: u16 = 97;
    /// `HOS_OPT_SPRINT_TOGGLE`: the Controls page's Toggle cell, not a row of this mod (see the module's docs).
    pub const SPRINT_TOGGLE: u16 = 98;
    /// `HOS_OPT_WALK_MODE`.
    pub const WALK_MODE: u16 = 49;
    /// `HOS_OPT_WALK_SPEED`.
    pub const WALK_SPEED: u16 = 50;
}

/// Walk mode's choices.
pub const WALK_MODE_CHOICES: [&str; 2] = ["Hold", "Toggle"];
/// Walk mode's hints, one a choice.
pub const WALK_MODE_HINTS: [&str; 2] =
    ["Link walks while the Walk key is held.", "One press of the Walk key walks, the next runs again."];

/// Walk speed's range: percent of the stick's way.
pub const WALK_SPEED_LO: i64 = 15;
/// ... its top.
pub const WALK_SPEED_HI: i64 = 90;
/// ... its step.
pub const WALK_SPEED_STEP: i64 = 5;
/// ... and its default.
pub const WALK_SPEED_DEFAULT: i64 = 45;

/// Where the rows go: the Controls tab, before its bindings grid (`menu::before("@Controls")`), by their order.
fn controls(order: i32) -> Section {
    Section {
        tab: Cow::Borrowed("controls"),
        heading: Cow::Borrowed(""),
        order,
        after: None,
        before: Some(Cow::Borrowed("@Controls")),
    }
}

fn row(
    key: &'static str,
    kind: SettingKind,
    default: SettingValue,
    label: &'static str,
    help: &'static str,
) -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(key),
        kind,
        default,
        label: Cow::Borrowed(label),
        help: Cow::Borrowed(help),
        section: controls(0),
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: None,
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// The mod's settings, in the tab's order (Walk mode 220, Walk speed 230, Sprint 240).
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        SettingDecl {
            section: controls(220),
            legacy_id: Some(legacy::WALK_MODE),
            ..row(
                WALK_MODE,
                SettingKind::Choice {
                    choices: Cow::Borrowed(&WALK_MODE_CHOICES),
                    hints: Cow::Borrowed(&WALK_MODE_HINTS),
                },
                SettingValue::Int(0),
                "Walk mode",
                "How the Walk key makes Link walk with the movement keys: while it is held, or from one press to the next. \
                 It is Caps Lock unless the Controls page changes it.",
            )
        },
        SettingDecl {
            section: controls(230),
            legacy_id: Some(legacy::WALK_SPEED),
            format: Format::PERCENT,
            ..row(
                WALK_SPEED,
                SettingKind::Slider { lo: WALK_SPEED_LO, hi: WALK_SPEED_HI, step: WALK_SPEED_STEP },
                SettingValue::Int(WALK_SPEED_DEFAULT),
                "Walk speed",
                "How far the movement keys tilt the stick while Link walks, in percent of the whole way. Controllers, the \
                 mouse and the camera keys are not changed.",
            )
        },
        SettingDecl {
            section: controls(240),
            legacy_id: Some(legacy::SPRINT),
            ..row(
                SPRINT,
                SettingKind::Toggle,
                SettingValue::Bool(false),
                "Sprint",
                "With Sprint On, by default hold Shift, or click and hold the left stick, while moving: Link runs without \
                 rolling, talking or picking things up, and moves as before once you let go. The Controls page's Sprint \
                 Toggle cell changes this to a press to start and stop. Turning Sprint on changes your controls: Shift \
                 moves from B to Sprint (B goes to V) and the left stick's press from LS to Sprint. Turning it off puts \
                 them back. Controls you rebound yourself are left alone; the Controls page's Sprint line rebinds it.",
            )
        },
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_rows_keep_their_keys_and_numbers() {
        let keys: Vec<(String, Option<u16>, i32)> =
            settings().into_iter().map(|s| (s.key.into_owned(), s.legacy_id, s.section.order)).collect();
        assert_eq!(
            keys,
            [
                ("walk_mode".to_owned(), Some(49), 220),
                ("walk_speed".to_owned(), Some(50), 230),
                ("sprint".to_owned(), Some(97), 240),
            ]
        );
    }

    #[test]
    fn every_row_is_kept_in_the_options_file_and_left_by_presets() {
        for s in settings() {
            assert_eq!(s.store, Store::Options, "{}", s.key);
            assert!(s.preset_exempt, "{}", s.key);
            assert!(!s.restart, "{}", s.key);
            assert_eq!(s.section.tab, "controls");
            assert_eq!(s.section.before.as_deref(), Some("@Controls"));
        }
    }

    #[test]
    fn the_defaults_are_the_menus() {
        let s = settings();
        assert_eq!(s[0].default, SettingValue::Int(0), "Walk mode: Hold");
        assert_eq!(s[1].default, SettingValue::Int(45));
        assert_eq!(s[1].format, Format::PERCENT, "Walk speed reads in percent, as the menu showed it");
        assert_eq!(s[2].default, SettingValue::Bool(false), "Sprint off");
    }
}
