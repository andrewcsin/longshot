//! Text speed's and Text size's rows (`gpu/vk/menu/gameplay.cpp`) as settings, declared in the mod's `mod.json`: the
//! same keys, labels, help, choices and places on the Gameplay tab, kept in the options file, and the old option
//! numbers input movies name them by (Text speed 5, `rx_option(5, 0)` in `host/nn_vi.c`; Text size 10,
//! `HOS_OPT_TEXT_SIZE`). Here: their keys and what the site takes of their values.

/// Text speed's key (`longshot_options.ini`).
pub const TEXT_SPEED: &str = "text_speed";
/// Text size's key.
pub const TEXT_SIZE: &str = "text_size";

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

#[cfg(test)]
mod tests {
    use super::*;
    use api::settings::{SettingValue, Store};

    #[test]
    fn the_keys_and_numbers_are_the_menus() {
        let s = crate::manifest().settings.into_owned();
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
