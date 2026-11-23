//! How a setting is declared: by a native mod in Rust, or by a script mod's `mod.json` (`settings`), read into the
//! same types.

use std::borrow::Cow;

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
}
