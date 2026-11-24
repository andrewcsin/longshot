//! Text speed's and Text size's rows (`gpu/vk/menu/gameplay.cpp`) as settings: the same keys, labels, help, choices
//! and places on the Gameplay tab, kept in the options file, and the old `HOS_OPT_*` numbers input movies name them
//! by.

use std::borrow::Cow;

use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// Text speed's key (`longshot_options.ini`).
pub const TEXT_SPEED: &str = "text_speed";
/// Text size's key.
pub const TEXT_SIZE: &str = "text_size";

/// Text speed's old option number (`rx_option(5, 0)` in `host/nn_vi.c`: it never had a named `HOS_OPT_*`).
pub const TEXT_SPEED_LEGACY: u16 = 5;
/// Text size's old option number (`HOS_OPT_TEXT_SIZE`).
pub const TEXT_SIZE_LEGACY: u16 = 10;

/// Text speed's choices, as the row shows them.
pub const SPEED_CHOICES: [&str; 4] = ["Normal", "2x", "4x", "Instant"];
/// Each Text speed choice's line of help.
pub const SPEED_HINTS: [&str; 4] = [
    "The game's own pace, with its pauses.",
    "Twice as fast.",
    "Four times as fast.",
    "Each page at once, as pressing A does.",
];

/// Text size's choices, as the row shows them.
pub const SIZE_CHOICES: [&str; 5] = ["Original", "110%", "125%", "150%", "175%"];
/// Each Text size choice's line of help.
pub const SIZE_HINTS: [&str; 5] =
    ["The game's original size.", "A little larger.", "Larger.", "Much larger.", "Largest."];

/// What a step's time is multiplied by at Instant: a page at once, one frame a pause (`host/nn_vi.c`'s 1e6).
pub const INSTANT: f32 = 1e6;

/// The scale of Text speed's choice: 1 for Normal and anything below it, 2 and 4, and [`INSTANT`] from 3 up (as
/// `host/nn_vi.c`'s `text_scale` read the row).
#[must_use]
pub fn speed_scale(choice: i64) -> f32 {
    match choice {
        1 => 2.0,
        2 => 4.0,
        c if c >= 3 => INSTANT,
        _ => 1.0,
    }
}

/// A choice's value as the game side's `i32`: one that does not fit is -1, out of every range (the game's own).
#[must_use]
pub fn choice(v: i64) -> i32 {
    i32::try_from(v).unwrap_or(-1)
}

/// A row of the Gameplay tab, before Report a bug as the menu places it, kept in the options file.
fn row(
    key: &'static str,
    kind: SettingKind,
    label: &'static str,
    help: &'static str,
    order: i32,
    legacy: u16,
) -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(key),
        kind,
        default: SettingValue::Int(0),
        label: Cow::Borrowed(label),
        help: Cow::Borrowed(help),
        section: Section {
            tab: Cow::Borrowed("gameplay"),
            heading: Cow::Borrowed(""),
            order,
            after: None,
            before: Some(Cow::Borrowed("bug_report")),
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: Some(legacy),
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// The mod's settings: Text speed, then Text size.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        row(
            TEXT_SPEED,
            SettingKind::Choice { choices: Cow::Borrowed(&SPEED_CHOICES), hints: Cow::Borrowed(&SPEED_HINTS) },
            "Text speed",
            "How fast the letters of dialogue and other messages appear.",
            320,
            TEXT_SPEED_LEGACY,
        ),
        row(
            TEXT_SIZE,
            SettingKind::Choice { choices: Cow::Borrowed(&SIZE_CHOICES), hints: Cow::Borrowed(&SIZE_HINTS) },
            "Text size",
            "How large the text of dialogue, Navi and signs is drawn.",
            330,
            TEXT_SIZE_LEGACY,
        ),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_keys_and_numbers_are_the_menus() {
        let s = settings();
        let keys: Vec<(&str, Option<u16>)> = s.iter().map(|d| (d.key.as_ref(), d.legacy_id)).collect();
        assert_eq!(keys, [("text_speed", Some(5)), ("text_size", Some(10))]);
        for d in &s {
            assert_eq!(d.store, Store::Options);
            assert_eq!(d.default, SettingValue::Int(0));
            assert!(d.preset_exempt);
            assert_eq!(d.section.tab, "gameplay");
        }
    }

    #[test]
    fn the_speed_of_each_choice() {
        assert!((speed_scale(0) - 1.0).abs() < f32::EPSILON);
        assert!((speed_scale(1) - 2.0).abs() < f32::EPSILON);
        assert!((speed_scale(2) - 4.0).abs() < f32::EPSILON);
        assert!((speed_scale(3) - INSTANT).abs() < f32::EPSILON);
        assert!((speed_scale(9) - INSTANT).abs() < f32::EPSILON, "past the last: Instant, as the C");
        assert!((speed_scale(-1) - 1.0).abs() < f32::EPSILON);
    }

    #[test]
    fn a_choice_that_does_not_fit_is_out_of_range() {
        assert_eq!(choice(3), 3);
        assert_eq!(choice(i64::MAX), -1);
    }
}
