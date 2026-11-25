//! How a setting is declared: by a mod's `mod.json` (`settings`), a script mod's and a built-in Rust mod's alike, read
//! into a [`SettingSpec`] and made into a [`SettingDecl`] by [`decl_of`], what the settings service and the menu's rows
//! take.

use std::borrow::Cow;
use std::collections::BTreeSet;
use std::sync::{Mutex, PoisonError};

use crate::manifest::setting::{SettingSpec, SettingType};

/// What a setting holds, and how the menu shows it.
#[derive(Debug, Clone, PartialEq)]
pub enum SettingKind {
    /// On or off.
    Toggle,
    /// One of a list, by index.
    Choice {
        /// The choices' labels, in order.
        choices: Cow<'static, [&'static str]>,
        /// Each choice's line of help under the row, or empty.
        hints: Cow<'static, [&'static str]>,
    },
    /// A whole number in a range, moved in steps.
    Slider {
        /// The lowest value.
        lo: i64,
        /// The highest value.
        hi: i64,
        /// The step.
        step: i64,
    },
    /// A number in a range.
    Number {
        /// The lowest value.
        lo: f64,
        /// The highest value.
        hi: f64,
        /// The step (0: any).
        step: f64,
    },
    /// Text, at most `max` bytes.
    Text {
        /// Its most bytes.
        max: usize,
    },
    /// A colour, `"#rrggbb"`.
    Color,
    /// A key and controller buttons.
    Keybind,
    /// A button: no value, an action when pressed (the menu's "Restart", "Open folder").
    Button,
}

/// A setting's value.
#[derive(Debug, Clone, PartialEq)]
pub enum SettingValue {
    /// A toggle's.
    Bool(bool),
    /// A choice's index, or a slider's value.
    Int(i64),
    /// A number's.
    Number(f64),
    /// A text's or a colour's.
    Text(String),
    /// A keybind's: its key's name and its buttons (`None`: none).
    Keybind {
        /// The key's name (`"F6"`).
        key: Option<String>,
        /// The controller buttons (`"L+R"`).
        pad: Option<String>,
    },
    /// A button's (none).
    None,
}

/// Where a setting's value is kept.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Store {
    /// The options file, `longshot_options.ini`, under the setting's key: the game's own settings, so a player's
    /// file reads the same as before.
    Options,
    /// The mod's own storage, global (one value for the PC).
    Global,
    /// The mod's own storage, per profile.
    Profile,
    /// The mod's own storage, per save.
    Save,
    /// Not kept: the default at every start (a Debug tab cheat row, which the menu never saved).
    Run,
}

/// How a slider's or a number's value reads on its row: `"50%"`, or the default's own text (`"100% (original)"`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Format {
    /// Its unit, right after the number (`"%"`), or empty.
    pub unit: Cow<'static, str>,
    /// The default value's own text, over the number and its unit, when given.
    pub default_text: Option<Cow<'static, str>>,
}

impl Format {
    /// The number alone.
    pub const PLAIN: Self = Self { unit: Cow::Borrowed(""), default_text: None };
    /// The number and `%`.
    pub const PERCENT: Self = Self { unit: Cow::Borrowed("%"), default_text: None };

    /// A percentage whose default reads `text` (`"100% (original)"`).
    #[must_use]
    pub const fn percent_with_default(text: &'static str) -> Self {
        Self { unit: Cow::Borrowed("%"), default_text: Some(Cow::Borrowed(text)) }
    }

    /// The row's text for a number already written out (`"50"`): with its unit, or the default's own text when it is
    /// the default.
    #[must_use]
    pub fn text(&self, number: &str, is_default: bool) -> String {
        match &self.default_text {
            Some(t) if is_default => t.to_string(),
            _ => format!("{number}{}", self.unit),
        }
    }
}

impl Default for Format {
    fn default() -> Self {
        Self::PLAIN
    }
}

/// Where a setting's row goes in the menu: its tab and its section (a heading), and its place among the rows there.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Section {
    /// The tab (`"gameplay"`, `"controls"`, `"graphics"`), or `"mods"` for a mod's own page.
    pub tab: Cow<'static, str>,
    /// The heading's key (`"accessibility"`), or empty for the tab's top.
    pub heading: Cow<'static, str>,
    /// The row's order among its neighbours (lower first).
    pub order: i32,
    /// A row it goes after (by key), when given.
    pub after: Option<Cow<'static, str>>,
    /// A row it goes before (by key), when given.
    pub before: Option<Cow<'static, str>>,
}

/// One declared setting.
#[derive(Debug, Clone, PartialEq)]
pub struct SettingDecl {
    /// Its key: the line in `longshot_options.ini` for [`Store::Options`] (never changed: players' files and
    /// `tests/test_menu_ini_keys.py`'s FROZEN hold it), else its id in `mod.json`.
    pub key: Cow<'static, str>,
    /// What it holds.
    pub kind: SettingKind,
    /// Its value until the player sets one.
    pub default: SettingValue,
    /// The row's label.
    pub label: Cow<'static, str>,
    /// The row's help text.
    pub help: Cow<'static, str>,
    /// Where its row goes.
    pub section: Section,
    /// A change takes effect at the next start.
    pub restart: bool,
    /// Quality presets leave it alone.
    pub preset_exempt: bool,
    /// Where its value is kept.
    pub store: Store,
    /// The old `HOS_OPT_*` number, kept only so an input movie that recorded a change of it by number replays.
    pub legacy_id: Option<u16>,
    /// The row is shown only while this other setting is not 0 / off: one of the mod's own by its key, or another
    /// system mod's as `system/<name>:<key>`.
    pub shown_if: Option<Cow<'static, str>>,
    /// How a slider's or a number's value reads on its row (no effect on other kinds).
    pub format: Format,
}

/// A text kept for as long as the game runs, once whatever its number of uses: a choice's labels and hints are the
/// menu's `&'static` ones, and a script mod declares its settings again at each start (a reload).
pub(crate) fn interned(text: &str) -> &'static str {
    static TEXTS: Mutex<BTreeSet<&'static str>> = Mutex::new(BTreeSet::new());
    let mut set = TEXTS.lock().unwrap_or_else(PoisonError::into_inner);
    if let Some(t) = set.get(text) {
        return t;
    }
    let t: &'static str = Box::leak(text.to_owned().into_boxed_str());
    set.insert(t);
    t
}

/// The row a mod's tab holds when its setting names no place: the Mods tab's page of the mod.
#[must_use]
pub fn own_page() -> Section {
    Section { tab: Cow::Borrowed("mods"), heading: Cow::Borrowed(""), order: 0, after: None, before: None }
}

/// A setting as `mod.json` declares it (read and checked: [`crate::manifest::setting::read`]), as the settings service
/// and the menu's rows take it. A slider of whole numbers is the menu's slider; one with a step that is not whole, a
/// number.
#[must_use]
pub fn decl_of(s: &SettingSpec) -> SettingDecl {
    let whole = |v: f64| v.fract() == 0.0 && v.abs() < 9e15;
    let num = |v: &serde_json::Value| v.as_f64().unwrap_or(0.0);
    #[allow(clippy::cast_possible_truncation, reason = "whole numbers of at most 9e15, checked")]
    let (kind, default, unit) = match &s.kind {
        SettingType::Toggle => (SettingKind::Toggle, SettingValue::Bool(s.default.as_bool().unwrap_or(false)), None),
        SettingType::Choice { options } => (
            SettingKind::Choice {
                choices: Cow::Owned(options.iter().map(|o| interned(o)).collect()),
                hints: Cow::Owned(s.hints.iter().map(|h| interned(h)).collect()),
            },
            SettingValue::Int(num(&s.default) as i64),
            None,
        ),
        SettingType::Slider { min, max, step, unit } if whole(*min) && whole(*max) && whole(*step) => (
            SettingKind::Slider { lo: *min as i64, hi: *max as i64, step: *step as i64 },
            SettingValue::Int(num(&s.default) as i64),
            unit.as_deref(),
        ),
        SettingType::Slider { min, max, step, unit } => (
            SettingKind::Number { lo: *min, hi: *max, step: *step },
            SettingValue::Number(num(&s.default)),
            unit.as_deref(),
        ),
        SettingType::Number { min, max, step, unit } => (
            SettingKind::Number { lo: min.unwrap_or(f64::MIN), hi: max.unwrap_or(f64::MAX), step: *step },
            SettingValue::Number(num(&s.default)),
            unit.as_deref(),
        ),
        SettingType::Text { max_length, .. } => (
            SettingKind::Text { max: *max_length },
            SettingValue::Text(s.default.as_str().unwrap_or("").to_owned()),
            None,
        ),
        SettingType::Color => {
            (SettingKind::Color, SettingValue::Text(s.default.as_str().unwrap_or("#ffffff").to_owned()), None)
        }
        SettingType::Keybind => {
            let part = |k: &str| s.default.get(k).and_then(serde_json::Value::as_str).map(str::to_owned);
            (SettingKind::Keybind, SettingValue::Keybind { key: part("key"), pad: part("pad") }, None)
        }
        SettingType::Button => (SettingKind::Button, SettingValue::None, None),
    };
    SettingDecl {
        key: Cow::Owned(s.id.clone()),
        kind,
        default,
        label: Cow::Owned(s.label.clone()),
        help: Cow::Owned(s.help.clone().unwrap_or_default()),
        section: s.place.clone().unwrap_or_else(own_page),
        restart: s.restart,
        preset_exempt: s.preset_exempt,
        store: s.store,
        legacy_id: s.legacy_id,
        shown_if: s.shown_if.clone().map(Cow::Owned),
        format: Format {
            unit: Cow::Owned(unit.unwrap_or("").to_owned()),
            default_text: s.default_text.clone().map(Cow::Owned),
        },
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_manifests_setting_is_the_menus_row() {
        let read = |j: serde_json::Value| crate::manifest::setting::read(&j, true).unwrap();
        let d = decl_of(&read(serde_json::json!({
            "id": "crt_filter", "type": "choice", "label": "CRT filter", "options": ["Off", "On"], "default": 1,
            "store": "options", "presetExempt": true, "hints": ["None.", "One."], "shownIf": "system/x:y",
            "place": { "tab": "graphics", "section": "screen", "after": "fullscreen_monitor", "order": 30 }
        })));
        assert_eq!((d.key.as_ref(), d.store, d.preset_exempt), ("crt_filter", Store::Options, true));
        assert_eq!(d.default, SettingValue::Int(1));
        assert!(matches!(&d.kind, SettingKind::Choice { choices, hints } if choices[1] == "On" && hints[0] == "None."));
        assert_eq!((d.section.tab.as_ref(), d.section.heading.as_ref(), d.section.order), ("graphics", "screen", 30));
        assert_eq!(d.shown_if.as_deref(), Some("system/x:y"));
        let fov = decl_of(&read(serde_json::json!({
            "id": "fov", "type": "slider", "label": "FOV", "min": 50, "max": 150, "step": 5, "default": 100,
            "unit": "%", "defaultText": "100% (original)", "legacyId": 51
        })));
        assert_eq!(
            (fov.kind, fov.default, fov.legacy_id),
            (SettingKind::Slider { lo: 50, hi: 150, step: 5 }, SettingValue::Int(100), Some(51))
        );
        assert_eq!((fov.store, fov.section.tab.as_ref()), (Store::Profile, "mods"), "its scope's, on its own page");
        assert_eq!(fov.format.text("100", true), "100% (original)");
        let half = decl_of(&read(serde_json::json!({ "id": "h", "type": "slider", "label": "H", "min": 0, "max": 1,
                                                     "step": 0.5 })));
        assert_eq!(half.kind, SettingKind::Number { lo: 0.0, hi: 1.0, step: 0.5 }, "a step that is not whole");
        assert!(std::ptr::eq(interned("Off"), interned("Off")), "a label kept once");
    }

    #[test]
    fn a_format_writes_the_unit_or_the_defaults_own_text() {
        assert_eq!(Format::PLAIN.text("40", true), "40");
        assert_eq!(Format::PERCENT.text("40", false), "40%");
        let fov = Format::percent_with_default("100% (original)");
        assert_eq!(fov.text("100", true), "100% (original)");
        assert_eq!(fov.text("120", false), "120%");
    }
}
