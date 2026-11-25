//! The Graphics tab's widescreen rows (`gpu/vk/menu/widescreen.cpp`) as the mod's settings: Ultrawide menus, HUD
//! layout, the nine rows of the Custom placement and its reset. Keys, labels, help, choices and ranges are the rows'
//! own; the two that had an `HOS_OPT_*` number keep it for input movies recorded before.
//!
//! The placement rows had no number of their own: the host read the three groups packed
//! (`HOS_OPT_HUD_HEALTH`, `_BUTTONS`, `_MINIMAP`, 72 to 74, [`crate::hud::pack_placement`]), which the menu made from
//! them and no movie recorded.

use std::borrow::Cow;

use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

use crate::hud::pack_placement;

/// Ultrawide menus' key.
pub const ULTRAWIDE_MENUS: &str = "ultrawide_menus";
/// HUD layout's key.
pub const HUD_LAYOUT: &str = "hud_layout";
/// Reset HUD placement's key (a button).
pub const RESET_HUD_PLACEMENT: &str = "reset_hud_placement";

/// Hearts and magic: across, up, size.
pub const HEALTH: [&str; 3] = ["hud_health_x", "hud_health_y", "hud_health_scale"];
/// Action and item buttons: across, up, size.
pub const BUTTONS: [&str; 3] = ["hud_buttons_x", "hud_buttons_y", "hud_buttons_scale"];
/// Minimap: across, up, size.
pub const MINIMAP: [&str; 3] = ["hud_minimap_x", "hud_minimap_y", "hud_minimap_scale"];

/// The old option numbers (`gpu/vk/vk_api.h`'s `HOS_OPT_*`).
pub mod legacy {
    /// `HOS_OPT_HUD_LAYOUT`.
    pub const HUD_LAYOUT: u16 = 71;
    /// `HOS_OPT_WIDE_MENUS`.
    pub const WIDE_MENUS: u16 = 102;
}

/// Ultrawide menus' value for Extended (`HOS_WIDE_MENUS_EXTENDED`).
pub const WIDE_MENUS_EXTENDED: i64 = 3;
/// HUD layout's value for Middle 16:9.
pub const HUD_LAYOUT_MIDDLE: i64 = 1;
/// HUD layout's value for Custom.
pub const HUD_LAYOUT_CUSTOM: i64 = 2;

/// Ultrawide menus' choices.
pub const WIDE_MENUS_CHOICES: [&str; 4] = ["Full width", "Centred, blurred sides", "Centred, black bars", "Extended"];
/// ... and their hints.
pub const WIDE_MENUS_HINTS: [&str; 4] = [
    "The menus stretched over the whole screen, as before.",
    "The menus in the middle 16:9; beside them, what the game draws there, out of focus.",
    "The menus in the middle 16:9; black beside them.",
    "The menus at their 16:9 size, what sits at their sides moved out to the screen's edges.",
];
/// HUD layout's choices.
pub const HUD_LAYOUT_CHOICES: [&str; 3] = ["Screen's edges", "Middle 16:9", "Custom"];
/// ... and their hints.
pub const HUD_LAYOUT_HINTS: [&str; 3] = [
    "The hearts, the buttons and the minimap at the screen's own edges and corners.",
    "The HUD where it is at 16:9, in the middle (fitted to the width on a narrower screen).",
    "Move and resize the hearts, buttons and minimap from their usual places.",
];

/// A placement row's move range, percent.
pub const MOVE_RANGE: (i64, i64) = (-15, 15);
/// A placement row's size range, percent.
pub const SIZE_RANGE: (i64, i64) = (75, 125);

/// Where the rows go: the Graphics tab's Screen section, after Fullscreen monitor, by their order.
fn graphics(order: i32) -> Section {
    Section {
        tab: Cow::Borrowed("graphics"),
        heading: Cow::Borrowed("screen"),
        order,
        after: Some(Cow::Borrowed("fullscreen_monitor")),
        before: None,
    }
}

fn row(
    key: &'static str,
    kind: SettingKind,
    default: SettingValue,
    label: &'static str,
    help: &'static str,
    order: i32,
) -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(key),
        kind,
        default,
        label: Cow::Borrowed(label),
        help: Cow::Borrowed(help),
        section: graphics(order),
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: None,
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// One of the Custom placement's rows: shown while the HUD layout is not Screen's edges (the menu showed them at
/// Custom only: a `shown_if` takes no value yet).
fn placement(key: &'static str, label: &'static str, help: &'static str, size: bool, order: i32) -> SettingDecl {
    let (lo, hi) = if size { SIZE_RANGE } else { MOVE_RANGE };
    SettingDecl {
        shown_if: Some(Cow::Borrowed(HUD_LAYOUT)),
        format: Format::PERCENT,
        ..row(
            key,
            SettingKind::Slider { lo, hi, step: 1 },
            SettingValue::Int(if size { 100 } else { 0 }),
            label,
            help,
            order,
        )
    }
}

const ACROSS: &str = "Move left or right as a share of the picture's width.";
const UP: &str = "Move down or up as a share of the picture's height.";

/// The mod's settings, in the tab's order.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        SettingDecl {
            legacy_id: Some(legacy::WIDE_MENUS),
            ..row(
                ULTRAWIDE_MENUS,
                SettingKind::Choice {
                    choices: Cow::Borrowed(&WIDE_MENUS_CHOICES),
                    hints: Cow::Borrowed(&WIDE_MENUS_HINTS),
                },
                SettingValue::Int(1),
                "Ultrawide menus",
                "With the Aspect ratio at the monitor's shape: the pause, item and map menus, and what shows beside them. \
                 Loading screens and pre-rendered movies, which draw no world either, get the same sides. Changes at once.",
                50,
            )
        },
        SettingDecl {
            legacy_id: Some(legacy::HUD_LAYOUT),
            ..row(
                HUD_LAYOUT,
                SettingKind::Choice {
                    choices: Cow::Borrowed(&HUD_LAYOUT_CHOICES),
                    hints: Cow::Borrowed(&HUD_LAYOUT_HINTS),
                },
                SettingValue::Int(0),
                "HUD layout",
                "Where the gameplay HUD sits. Custom starts at the screen's edges and lets you place and resize its \
                 groups. Changes at once.",
                60,
            )
        },
        placement(HEALTH[0], "Hearts and magic horizontal", ACROSS, false, 61),
        placement(HEALTH[1], "Hearts and magic vertical", UP, false, 62),
        placement(HEALTH[2], "Hearts and magic size", "Resize the hearts and magic together.", true, 63),
        placement(BUTTONS[0], "Action and item buttons horizontal", ACROSS, false, 64),
        placement(BUTTONS[1], "Action and item buttons vertical", UP, false, 65),
        placement(
            BUTTONS[2],
            "Action and item buttons size",
            "Resize the action prompts and equipped item buttons.",
            true,
            66,
        ),
        placement(MINIMAP[0], "Minimap horizontal", ACROSS, false, 67),
        placement(MINIMAP[1], "Minimap vertical", UP, false, 68),
        placement(MINIMAP[2], "Minimap size", "Resize the minimap during gameplay.", true, 69),
        SettingDecl {
            shown_if: Some(Cow::Borrowed(HUD_LAYOUT)),
            ..row(
                RESET_HUD_PLACEMENT,
                SettingKind::Button,
                SettingValue::None,
                "Reset HUD placement",
                "Restore the three HUD groups to their default positions and sizes.",
                70,
            )
        },
    ]
}

/// The placement rows' values to set for Reset HUD placement: no move, 100%.
#[must_use]
pub fn reset_values() -> Vec<(&'static str, SettingValue)> {
    [HEALTH, BUTTONS, MINIMAP]
        .into_iter()
        .flat_map(|g| [(g[0], SettingValue::Int(0)), (g[1], SettingValue::Int(0)), (g[2], SettingValue::Int(100))])
        .collect()
}

/// A group's three rows' values packed as the host read them (`menu_sync_hud_placement`).
#[must_use]
pub fn packed(x: i64, y: i64, scale: i64) -> i32 {
    let c = |v: i64| i32::try_from(v).unwrap_or(0);
    pack_placement(c(x), c(y), c(scale))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hud::DEFAULT_PLACEMENT;

    #[test]
    fn the_rows_keep_their_keys() {
        let keys: Vec<String> = settings().into_iter().map(|s| s.key.into_owned()).collect();
        assert_eq!(
            keys,
            [
                "ultrawide_menus",
                "hud_layout",
                "hud_health_x",
                "hud_health_y",
                "hud_health_scale",
                "hud_buttons_x",
                "hud_buttons_y",
                "hud_buttons_scale",
                "hud_minimap_x",
                "hud_minimap_y",
                "hud_minimap_scale",
                "reset_hud_placement",
            ]
        );
    }

    #[test]
    fn the_numbered_rows_keep_their_numbers_and_defaults() {
        let s = settings();
        assert_eq!((s[0].legacy_id, &s[0].default), (Some(102), &SettingValue::Int(1)), "Centred, blurred sides");
        assert_eq!((s[1].legacy_id, &s[1].default), (Some(71), &SettingValue::Int(0)), "Screen's edges");
        assert!(s[2..].iter().all(|r| r.legacy_id.is_none() && r.shown_if.as_deref() == Some(HUD_LAYOUT)));
        assert!(
            s[2..11].iter().all(|r| r.format == Format::PERCENT),
            "the placement rows read in percent, as the menu showed them"
        );
        assert!(s.iter().all(|r| r.store == Store::Options && r.preset_exempt && !r.restart));
    }

    #[test]
    fn a_reset_packs_to_the_default() {
        let v = reset_values();
        assert_eq!(v.len(), 9);
        let get = |k: &str| match v.iter().find(|(key, _)| *key == k).map(|(_, v)| v) {
            Some(SettingValue::Int(i)) => *i,
            _ => panic!("{k}"),
        };
        assert_eq!(packed(get(HEALTH[0]), get(HEALTH[1]), get(HEALTH[2])), DEFAULT_PLACEMENT);
        assert_eq!(packed(-15, 15, 125), (-15 + 16) | (31 << 6) | (125 << 12));
    }
}
