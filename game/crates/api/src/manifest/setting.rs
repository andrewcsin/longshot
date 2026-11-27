//! Declared settings (spec 11.5; `docs/modding/settings.md` has every rule for authors, and the launcher keeps
//! the same: `tests/mod_vectors/manifest.json`): what a setting is, the values it takes, and its values' JSON forms.
//!
//! A script mod's settings come from its `mod.json` ([`read`]); a native mod's from its
//! [`SettingDecl`](crate::settings::SettingDecl)s, made into the same [`SettingSpec`] by the settings service. The
//! checks and the JSON forms are the same for both.

use serde_json::Value as J;

use crate::json;
use crate::settings::{Codec, NativeUse, Reader, Section, Store};

/// Settings one mod declares, at most.
pub const SETTINGS_MAX: usize = 64;
/// The most bytes of a setting's id.
pub const ID_MAX: usize = 64;
/// The most bytes of a label, and of each choice's option.
pub const LABEL_MAX: usize = 128;
/// The most bytes of a help text.
pub const HELP_MAX: usize = 1024;
/// A choice's options, at most.
pub const OPTIONS_MAX: usize = 64;
/// The most bytes of a slider's or a number's unit.
pub const UNIT_MAX: usize = 16;
/// A text's `maxLength`, at most.
pub const TEXT_MAX: usize = 4096;
/// A text's `maxLength` when it gives none.
pub const TEXT_DEFAULT: usize = 256;
/// The most bytes of a key's or a button's name.
pub const KEY_MAX: usize = 32;
/// A slider's steps from its min to its max, at most (the menu moves it a step a press).
pub const STEPS_MAX: f64 = 10_000.0;

/// Where a setting's value is kept: the mod's storage scopes, in storage's order.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum SettingScope {
    /// One value for the PC.
    Global,
    /// One value per mod list (the default).
    Profile,
    /// One value per save, following the game's save slot.
    Save,
}

impl SettingScope {
    /// Its name in `mod.json`.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            SettingScope::Global => "global",
            SettingScope::Profile => "profile",
            SettingScope::Save => "save",
        }
    }

    /// The scope of that name.
    #[must_use]
    pub fn by_name(s: &str) -> Option<Self> {
        [SettingScope::Global, SettingScope::Profile, SettingScope::Save].into_iter().find(|c| c.name() == s)
    }
}

/// What a setting holds, with what each type has of its own.
#[derive(Debug, Clone, PartialEq)]
pub enum SettingType {
    /// `true` or `false`.
    Toggle,
    /// One of a list, by index.
    Choice {
        /// The options' labels.
        options: Vec<String>,
    },
    /// A number from `min` to `max`, on a step from `min`.
    Slider {
        /// Its lowest.
        min: f64,
        /// Its highest.
        max: f64,
        /// Its step (1 when not given).
        step: f64,
        /// Its unit, `None` for none.
        unit: Option<String>,
    },
    /// A finite number, within its bounds when it has them (and on a step from `min`, or 0, when it has a step).
    Number {
        /// Its lowest, when it has one.
        min: Option<f64>,
        /// Its highest, when it has one.
        max: Option<f64>,
        /// Its step (0: any).
        step: f64,
        /// Its unit, `None` for none.
        unit: Option<String>,
    },
    /// Text of at most `max_length` bytes with no control character.
    Text {
        /// Its most bytes of UTF-8.
        max_length: usize,
        /// Shown as dots, never logged.
        secret: bool,
    },
    /// A key and a controller button: `{"key": name or null, "pad": name or null}`.
    Keybind,
    /// `"#rrggbb"`.
    Color,
    /// A button of a native mod's: no value (`null`), an action when pressed.
    Button,
    /// A control of the Controls page (Longshot's own `system/controls`): `true` or `false`, its Toggle column; its
    /// inputs are the host's lines (`api::settings::SettingKind::Binding`).
    Binding {
        /// It takes gamepad inputs (`"pad": true`).
        pad: bool,
        /// It has a Toggle column (`"toggle": true`).
        toggle: bool,
    },
}

impl SettingType {
    /// Its name in `mod.json`.
    #[must_use]
    pub fn name(&self) -> &'static str {
        match self {
            SettingType::Toggle => "toggle",
            SettingType::Choice { .. } => "choice",
            SettingType::Slider { .. } => "slider",
            SettingType::Number { .. } => "number",
            SettingType::Text { .. } => "text",
            SettingType::Keybind => "keybind",
            SettingType::Color => "color",
            SettingType::Button => "button",
            SettingType::Binding { .. } => "binding",
        }
    }
}

/// A `"displayScale"`, at most.
pub const DISPLAY_SCALE_MAX: f64 = 1e6;
/// The decimals a `"displayScale"` may have, at most (`0.0001`).
pub const DISPLAY_DECIMALS_MAX: usize = 4;

/// The decimals a value shown times `scale` is written with: as many as `scale` has (`0.1` one, `0.25` two, `10`
/// none); `None` for a scale with more than [`DISPLAY_DECIMALS_MAX`].
#[must_use]
pub fn scale_decimals(scale: f64) -> Option<usize> {
    if !(scale.is_finite() && scale > 0.0) {
        return None;
    }
    (0..=DISPLAY_DECIMALS_MAX).find(|&d| {
        let k = scale * [1.0, 10.0, 100.0, 1000.0, 10000.0][d];
        (k - k.round()).abs() < 1e-9 * k.max(1.0)
    })
}

/// A value as a row with `scale` shows it (`40` at `0.1`: `"4.0"`); `None` for a scale [`scale_decimals`] refuses.
#[must_use]
pub fn scaled_text(value: f64, scale: f64) -> Option<String> {
    let d = scale_decimals(scale)?;
    Some(format!("{:.d$}", value * scale))
}

/// One declared setting.
#[derive(Debug, Clone, PartialEq)]
pub struct SettingSpec {
    /// Its id: a lower-case letter, then letters, digits and `_` (a property name in every language the API has); one
    /// kept in the options file or for the run (`"store"`) may hold a `-` too, as an options line's key may.
    pub id: String,
    /// Its row's label.
    pub label: String,
    /// Its row's help, `None` for none.
    pub help: Option<String>,
    /// What it holds.
    pub kind: SettingType,
    /// Where its value is kept ("profile" when not given).
    pub scope: SettingScope,
    /// A change takes effect at the next start.
    pub restart: bool,
    /// Its default, in its canonical JSON form ([`json_of`] of it).
    pub default: J,
    /// Where its value is kept: `"store"` (`"options"`: `longshot_options.ini` under its id; `"run"`: for the run
    /// alone), else its scope's storage ([`Store::Global`], [`Store::Profile`], [`Store::Save`]).
    pub store: Store,
    /// Its row's place in the Insert menu (`"place"`: tab, section, after or before a key, order); `None` for the mod's
    /// own page in the Mods tab alone.
    pub place: Option<Section>,
    /// Quality presets leave it alone (`"presetExempt"`).
    pub preset_exempt: bool,
    /// Its row is shown only while this setting is not 0 or off (`"shownIf"`): one of the mod's own by its id, or
    /// another mod's as `<mod id>:<id>`.
    pub shown_if: Option<String>,
    /// A choice's line of help per option, shown under its row (`"hints"`; empty for none).
    pub hints: Vec<String>,
    /// A slider's or a number's own text at its default (`"defaultText"`: `"100% (original)"`).
    pub default_text: Option<String>,
    /// A slider's or a number's value as its row shows it, times this (`"displayScale"`: `0.1` shows a value kept in
    /// tenths, `40`, as `4.0`); `None` the value itself. The value kept and set stays the unscaled one.
    pub display_scale: Option<f64>,
    /// (system mods only, until input movies name settings by key: the clean break takes it away) its old `HOS_OPT_*`
    /// number, which an input movie recorded before holds.
    pub legacy_id: Option<u16>,
    /// Its ids before (`"renamedFrom"`: one id or a list, newest first): a value kept under an old id and none under this
    /// one is read as this setting's, and written back under this id alone.
    pub renamed_from: Vec<String>,
    /// (Longshot's own area mods only) who reads it natively and how it is written: [`NativeUse`].
    pub native: NativeUse,
}

impl SettingSpec {
    /// Its default as JSON text: what `get` gives while nothing is stored.
    #[must_use]
    pub fn default_json(&self) -> String {
        json_of(self, &self.default)
    }

    /// Whether it is a secret text (its value never logged).
    #[must_use]
    pub fn secret(&self) -> bool {
        matches!(self.kind, SettingType::Text { secret: true, .. })
    }
}

/// The names a keybind's key may have (the menu's keybind rows' and `longshot/ui`'s Keybind's): A to Z, 0 to 9, F1 to
/// F24, Num0 to Num9, and the named ones.
#[must_use]
pub fn key_ok(k: &str) -> bool {
    let b = k.as_bytes();
    if b.len() == 1 && (b[0].is_ascii_uppercase() || b[0].is_ascii_digit()) {
        return true;
    }
    if b.len() == 4 && k.starts_with("Num") && b[3].is_ascii_digit() {
        return true;
    }
    if (b.len() == 2 || b.len() == 3) && b[0] == b'F' && b[1].is_ascii_digit() && b[1] != b'0' {
        let f = if b.len() == 2 {
            u32::from(b[1] - b'0')
        } else if b[2].is_ascii_digit() {
            u32::from(b[1] - b'0') * 10 + u32::from(b[2] - b'0')
        } else {
            0
        };
        return (1..=24).contains(&f);
    }
    KEY_NAMES.contains(&k)
}

/// The keys a keybind names by a word or a sign (beside A to Z, 0 to 9, F1 to F24 and Num0 to Num9).
pub(crate) const KEY_NAMES: [&str; 38] = [
    "Backspace",
    "Tab",
    "Enter",
    "Shift",
    "Ctrl",
    "Alt",
    "Space",
    "PageUp",
    "PageDown",
    "End",
    "Home",
    "Left",
    "Up",
    "Right",
    "Down",
    "Delete",
    "Num*",
    "Num+",
    "Num-",
    "Num.",
    "Num/",
    "LShift",
    "RShift",
    "LCtrl",
    "RCtrl",
    "LAlt",
    "RAlt",
    ";",
    "=",
    ",",
    "-",
    ".",
    "/",
    "`",
    "[",
    "\\",
    "]",
    "'",
];

/// The names a controller button may have, by the Switch's own labels.
#[must_use]
pub fn pad_ok(p: &str) -> bool {
    pad_chord(p).is_some()
}

/// The controller's buttons in the API's order (`PadButton`'s): each by its `PadButton` name, and the Mods tab's name
/// where it has another (`Up`, `LStick`).
const PAD_NAMES: [(&str, &str); 16] = [
    ("a", "a"),
    ("b", "b"),
    ("x", "x"),
    ("y", "y"),
    ("l", "l"),
    ("r", "r"),
    ("zl", "zl"),
    ("zr", "zr"),
    ("plus", "plus"),
    ("minus", "minus"),
    ("ls", "lstick"),
    ("rs", "rstick"),
    ("dpadLeft", "left"),
    ("dpadUp", "up"),
    ("dpadRight", "right"),
    ("dpadDown", "down"),
];

/// A keybind's `pad`: one controller button or a chord of them joined with `+` (`"ZR"`, `"L+R"`, `"minus+rs"`), each
/// by its `PadButton` name or the Mods tab's (`Up`, `LStick`), in any case. Its buttons' bits in `PadButton`'s order,
/// `None` when a part is no button. The one reader of a pad: the manifest's check and `input.action` both.
#[must_use]
pub fn pad_chord(text: &str) -> Option<u32> {
    let mut out = 0;
    for part in text.split('+') {
        let i =
            PAD_NAMES.iter().position(|(n, alias)| n.eq_ignore_ascii_case(part) || alias.eq_ignore_ascii_case(part))?;
        out |= 1 << i;
    }
    Some(out)
}

fn color_ok(c: &str) -> bool {
    c.len() == 7 && c.starts_with('#') && c[1..].bytes().all(|b| b.is_ascii_hexdigit())
}

/// `v` on a step of `step` from `from`, within a millionth of a step (decimal steps such as 0.1 are not exact in binary).
fn on_step(v: f64, from: f64, step: f64) -> bool {
    let k = (v - from) / step;
    if !(k < 1e15 && k > -1e15) {
        return false; // (past where a double holds every step)
    }
    let r = (k.abs() + 0.5).trunc().copysign(k);
    (k - r).abs() < 1e-6
}

fn whole_in(v: &J, lo: f64, hi: f64) -> bool {
    v.as_f64().is_some_and(|n| n >= lo && n <= hi && n.fract() == 0.0)
}

fn finite(v: &J) -> bool {
    v.as_f64().is_some_and(f64::is_finite)
}

/// Text of at most `max` bytes with no control character (the empty text too).
pub(crate) fn setting_text_ok(s: &str, max: usize) -> bool {
    s.len() <= max && !s.bytes().any(|c| c < 0x20 || c == 0x7f)
}

/// Text of 1 to `max` bytes with no control character.
pub(crate) fn text_ok(s: &str, max: usize) -> bool {
    !s.is_empty() && setting_text_ok(s, max)
}

/// Whether `v` is one of `s`'s values; why not when it is not.
pub fn value_ok(s: &SettingSpec, v: &J) -> Result<(), String> {
    let g = |x: f64| json::printf_g(x, 6);
    match &s.kind {
        SettingType::Toggle => v.as_bool().map(|_| ()).ok_or_else(|| "a toggle is true or false".into()),
        SettingType::Choice { options } => {
            let n = options.len();
            // (a choice whose options go on with a list only the renderer or the host knows, `choicesFrom`: any index
            // past its own; the list's end is the codec's to check, api::settings::service options_lines)
            if s.native.choices_from.is_some() && whole_in(v, 0.0, f64::from(i32::MAX)) {
                return Ok(());
            }
            if whole_in(v, 0.0, n as f64 - 1.0) {
                Ok(())
            } else {
                Err(format!("a choice is the index of one of its {n} options, 0 to {}", n as i64 - 1))
            }
        }
        SettingType::Slider { min, max, step, .. } => {
            let Some(n) = v.as_f64().filter(|n| n >= min && n <= max) else {
                return Err(format!("a number from {} to {}", g(*min), g(*max)));
            };
            if !on_step(n, *min, *step) {
                return Err(format!("{} is not on a step of {} from {}", g(n), g(*step), g(*min)));
            }
            Ok(())
        }
        SettingType::Number { min, max, step, .. } => {
            let Some(n) = v.as_f64() else { return Err("a number".into()) };
            if min.is_some_and(|lo| n < lo) || max.is_some_and(|hi| n > hi) {
                return Err(match (min, max) {
                    (Some(lo), Some(hi)) => format!("a number from {} to {}", g(*lo), g(*hi)),
                    (Some(lo), None) => format!("a number of at least {}", g(*lo)),
                    (None, Some(hi)) => format!("a number of at most {}", g(*hi)),
                    (None, None) => unreachable!("a bound was passed"),
                });
            }
            let from = min.unwrap_or(0.0);
            if *step > 0.0 && !on_step(n, from, *step) {
                return Err(format!("{} is not on a step of {} from {}", g(n), g(*step), g(from)));
            }
            Ok(())
        }
        SettingType::Text { max_length, .. } => match v.as_str() {
            None => Err("a text is a string".into()),
            Some(t) if !setting_text_ok(t, *max_length) => {
                Err(format!("a text of at most {max_length} bytes, with no control character (no line break)"))
            }
            Some(_) => Ok(()),
        },
        SettingType::Keybind => {
            let Some(o) = v.as_object() else {
                return Err("a keybind is {\"key\": a key's name or null, \"pad\": a button's name or null}".into());
            };
            for (k, f) in o {
                let key = k == "key";
                if !key && k != "pad" {
                    let k: String = k.chars().take(32).collect();
                    return Err(format!("a keybind has \"key\" and \"pad\", not \"{k}\""));
                }
                if f.is_null() {
                    continue;
                }
                let ok = f.as_str().is_some_and(|n| if key { key_ok(n) } else { pad_ok(n) });
                if !ok {
                    return Err(if key {
                        "\"key\" is a key's name, such as \"F6\", \"K\" or \"Space\", or null".into()
                    } else {
                        "\"pad\" is a button's name, such as \"L\", \"ZR\" or \"Minus\", or null".into()
                    });
                }
            }
            Ok(())
        }
        SettingType::Color => {
            if v.as_str().is_some_and(color_ok) {
                Ok(())
            } else {
                Err("a color is \"#rrggbb\"".into())
            }
        }
        SettingType::Button => {
            if v.is_null() {
                Ok(())
            } else {
                Err("a button has no value".into())
            }
        }
        SettingType::Binding { toggle, .. } => match v.as_bool() {
            Some(on) if on && !toggle => Err("a binding with no Toggle column is false".into()),
            Some(_) => Ok(()),
            None => Err("a binding's value is its Toggle, true or false".into()),
        },
    }
}

/// A value of `s` (one [`value_ok`] took) as the JSON text a setting's value is kept as: numbers as the C wrote them,
/// a colour in lower case, a keybind as `{"key":..,"pad":..}`.
#[must_use]
pub fn json_of(s: &SettingSpec, v: &J) -> String {
    match &s.kind {
        SettingType::Toggle | SettingType::Binding { .. } => {
            if v.as_bool() == Some(true) { "true" } else { "false" }.into()
        }
        SettingType::Choice { .. } | SettingType::Slider { .. } | SettingType::Number { .. } => {
            json::number(v.as_f64().unwrap_or(0.0))
        }
        SettingType::Text { .. } => json::string(v.as_str().unwrap_or("")),
        SettingType::Color => json::string(&v.as_str().unwrap_or("#ffffff").to_ascii_lowercase()),
        SettingType::Keybind => {
            let part = |k: &str| v.get(k).and_then(J::as_str).map_or_else(|| "null".to_owned(), json::string);
            format!("{{\"key\":{},\"pad\":{}}}", part("key"), part("pad"))
        }
        SettingType::Button => "null".into(),
    }
}

/// A setting's id as `mod.json` may give it: `line`, one kept in the options file or for the run, may hold a `-` or a
/// `:` (an options line's key as players' files hold it: `no-clip_flight`, `autosave:`).
fn id_ok(s: &str, line: bool) -> bool {
    let b = s.as_bytes();
    !b.is_empty()
        && b.len() <= ID_MAX
        && b[0].is_ascii_lowercase()
        && b[1..].iter().all(|&c| c.is_ascii_alphanumeric() || c == b'_' || (line && (c == b'-' || c == b':')))
}

/// One of `"reads"`: another mod's id and one of its settings' (`system/cheats:debug_tools`).
#[must_use]
pub fn read_ok(s: &str) -> bool {
    s.split_once(':').is_some_and(|(m, k)| super::id_valid(m) && id_ok(k, true))
}

/// A `"shownIf"`: a setting's id, or a mod's id and a setting's (`system/crt:crt_filter`).
fn shown_if_ok(s: &str) -> bool {
    match s.split_once(':') {
        Some((m, k)) => super::id_valid(m) && id_ok(k, true),
        None => id_ok(s, true),
    }
}

/// A setting's `"place"`: `{"tab": .., "section"?: .., "after"? | "before"?: <key>, "order"?: <integer>}`, each name 1
/// to 64 bytes with no control character.
pub(crate) fn place_of(p: &J) -> Result<crate::settings::Section, String> {
    let Some(o) = p.as_object() else {
        return Err("an object of \"tab\", \"section\", \"after\", \"before\" and \"order\"".into());
    };
    if let Some(k) = o.keys().find(|k| !["tab", "section", "after", "before", "order"].contains(&k.as_str())) {
        return Err(format!("\"{}\" is not a field of a place", k.chars().take(32).collect::<String>()));
    }
    let name = |field: &str| -> Result<Option<String>, String> {
        match o.get(field) {
            None => Ok(None),
            Some(v) => match v.as_str() {
                Some(s) if text_ok(s, 64) => Ok(Some(s.to_owned())),
                _ => Err(format!("\"{field}\" is a row's key or a section's id, 1 to 64 bytes")),
            },
        }
    };
    let Some(tab) = name("tab")? else { return Err("\"tab\" is required".into()) };
    let (after, before) = (name("after")?, name("before")?);
    if after.is_some() && before.is_some() {
        return Err("one of \"after\" and \"before\"".into());
    }
    let order = match o.get("order") {
        None => 0,
        Some(v) => match v.as_i64().and_then(|n| i32::try_from(n).ok()) {
            Some(n) => n,
            None => return Err("\"order\" is a whole number".into()),
        },
    };
    Ok(crate::settings::Section {
        tab: tab.into(),
        heading: name("section")?.unwrap_or_default().into(),
        order,
        after: after.map(Into::into),
        before: before.map(Into::into),
    })
}

/// One entry of `"settings"` read and checked as `settings.md` says; why not (the field at fault is `"settings"`).
/// `system`: Longshot's own system mod's manifest, which alone may name a `legacyId` (until input
/// movies name settings by key: the clean break) and have a `"button"`.
pub fn read(x: &J, system: bool) -> Result<SettingSpec, String> {
    let Some(obj) = x.as_object() else { return Err("an entry that is not an object".into()) };
    let store = match obj.get("store") {
        None => None,
        Some(J::String(s)) if s == "options" => Some(Store::Options),
        Some(J::String(s)) if s == "run" => Some(Store::Run),
        Some(_) => {
            let id: String = obj.get("id").and_then(J::as_str).unwrap_or("").chars().take(80).collect();
            return Err(format!("\"{id}\": \"store\" is \"options\" or \"run\""));
        }
    };
    let id = match obj.get("id").and_then(J::as_str) {
        None => return Err("a setting without an \"id\" (a string)".into()),
        Some(id) if !id_ok(id, store.is_some()) => {
            let id: String = id.chars().take(80).collect();
            return Err(format!(
                "\"{id}\" is not a setting's id (a lower-case letter, then letters, digits and _, at most {ID_MAX})"
            ));
        }
        Some(id) => id.to_owned(),
    };
    let what = format!("\"{id}\"");
    let bad = |m: String| Err(format!("{what}: {m}"));
    if obj.contains_key("native") {
        return bad("there is no \"native\" object: its fields (store, presetExempt, shownIf, hints, defaultText) are the setting's own".into());
    }
    let ty = obj.get("type").and_then(J::as_str).unwrap_or("");
    if (ty == "button" || ty == "binding") && !system {
        return bad(format!("\"{ty}\" is for Longshot's own built-in mods"));
    }
    if !["toggle", "choice", "slider", "number", "text", "keybind", "color", "button", "binding"].contains(&ty) {
        return bad("\"type\" is one of toggle, choice, slider, number, text, keybind, color".into());
    }
    let label = match obj.get("label").and_then(J::as_str) {
        Some(l) if text_ok(l, LABEL_MAX) => l.to_owned(),
        _ => return bad(format!("\"label\" is text of 1 to {LABEL_MAX} bytes, with no control character")),
    };
    let help = match obj.get("help") {
        None => None,
        Some(h) => match h.as_str() {
            Some(h) if text_ok(h, HELP_MAX) => Some(h.to_owned()),
            _ => return bad(format!("\"help\" is text of 1 to {HELP_MAX} bytes, with no control character")),
        },
    };
    let scope = match obj.get("scope") {
        None => SettingScope::Profile,
        Some(_) if store.is_some() => return bad("\"store\" or \"scope\": one, not both".into()),
        Some(s) => match s.as_str().and_then(SettingScope::by_name) {
            Some(s) => s,
            None => return bad("\"scope\" is \"global\", \"profile\" or \"save\"".into()),
        },
    };
    let store = store.unwrap_or(match scope {
        SettingScope::Global => Store::Global,
        SettingScope::Profile => Store::Profile,
        SettingScope::Save => Store::Save,
    });
    // (a value kept in the options file or for the run is one for the PC: its scope as the checks see it)
    let scope = if matches!(store, Store::Options | Store::Run) { SettingScope::Global } else { scope };
    let flag = |field: &str| -> Result<bool, String> {
        match obj.get(field) {
            None => Ok(false),
            Some(v) => v.as_bool().ok_or_else(|| format!("{what}: \"{field}\" is true or false")),
        }
    };
    let preset_exempt = flag("presetExempt")?;
    let shown_if = match obj.get("shownIf") {
        None => None,
        Some(J::String(s)) if shown_if_ok(s) => Some(s.clone()),
        Some(_) => return bad("\"shownIf\" is a setting's id, or a mod's id and a setting's: \"owner/name:id\"".into()),
    };
    let hints = match obj.get("hints") {
        None => Vec::new(),
        Some(_) if ty != "choice" => return bad("\"hints\" is for a choice".into()),
        Some(J::Array(a)) => {
            let mut out = Vec::with_capacity(a.len());
            for h in a {
                match h.as_str() {
                    Some(h) if setting_text_ok(h, HELP_MAX) => out.push(h.to_owned()),
                    _ => return bad(format!("a hint is text of at most {HELP_MAX} bytes, with no control character")),
                }
            }
            out
        }
        Some(_) => return bad("\"hints\" is a list of texts, one an option".into()),
    };
    let default_text = match obj.get("defaultText") {
        None => None,
        Some(_) if ty != "slider" && ty != "number" => return bad("\"defaultText\" is for a slider or a number".into()),
        Some(J::String(t)) if text_ok(t, LABEL_MAX) => Some(t.clone()),
        Some(_) => return bad(format!("\"defaultText\" is text of 1 to {LABEL_MAX} bytes")),
    };
    let display_scale = match obj.get("displayScale") {
        None => None,
        Some(_) if ty != "slider" && ty != "number" => {
            return bad("\"displayScale\" is for a slider or a number".into());
        }
        Some(v) => match v.as_f64() {
            Some(k) if k > 0.0 && k <= DISPLAY_SCALE_MAX && scale_decimals(k).is_some() => Some(k),
            _ => {
                return bad(format!(
                    "\"displayScale\" is a number above 0, at most {DISPLAY_SCALE_MAX}, with at most \
                     {DISPLAY_DECIMALS_MAX} decimals"
                ));
            }
        },
    };
    let legacy_id = match obj.get("legacyId") {
        None => None,
        Some(_) if !system => return bad("\"legacyId\" is for Longshot's own built-in mods".into()),
        Some(v) => Some(
            v.as_u64()
                .and_then(|v| u16::try_from(v).ok())
                .ok_or_else(|| format!("{what}: \"legacyId\" is an option's old number, 0 to 65535"))?,
        ),
    };
    let renamed_from = match obj.get("renamedFrom") {
        None => Vec::new(),
        Some(v) => {
            let ids: Vec<&J> = match v {
                J::Array(a) => a.iter().collect(),
                one => vec![one],
            };
            let mut out: Vec<String> = Vec::with_capacity(ids.len());
            for v in ids {
                match v.as_str() {
                    Some(old)
                        if id_ok(old, matches!(store, Store::Options | Store::Run))
                            && old != id
                            && !out.iter().any(|o| o == old) =>
                    {
                        out.push(old.to_owned());
                    }
                    _ => {
                        return bad(
                            "\"renamedFrom\" is its old id, or a list of them: each a setting's id, not its own, once"
                                .into(),
                        );
                    }
                }
            }
            out
        }
    };
    let restart = match obj.get("restart") {
        None => false,
        Some(r) => match r.as_bool() {
            Some(r) => r,
            None => return bad("\"restart\" is true or false".into()),
        },
    };
    let secret = match obj.get("secret") {
        None => false,
        Some(r) => match r.as_bool() {
            None => return bad("\"secret\" is true or false".into()),
            Some(_) if ty != "text" => return bad("\"secret\" is for a text".into()),
            Some(r) => r,
        },
    };
    let place = match obj.get("place") {
        None => None,
        Some(p) => match place_of(p) {
            Ok(p) => Some(p),
            Err(m) => return bad(format!("\"place\": {m}")),
        },
    };
    // (a field of another type's is refused, so a mistyped setting is found here and not by a player)
    let own: [(&str, &[&str]); 7] = [
        ("toggle", &["binding"]),
        ("options", &["choice"]),
        ("min", &["slider", "number"]),
        ("max", &["slider", "number"]),
        ("step", &["slider", "number"]),
        ("unit", &["slider", "number"]),
        ("maxLength", &["text"]),
    ];
    for (field, types) in own {
        if obj.contains_key(field) && !types.contains(&ty) {
            return bad(format!("\"{field}\" is not a field of a {ty}"));
        }
    }
    let unit = match obj.get("unit") {
        None => None,
        Some(u) => match u.as_str() {
            Some(u) if text_ok(u, UNIT_MAX) => Some(u.to_owned()),
            _ => return bad(format!("\"unit\" is text of 1 to {UNIT_MAX} bytes")),
        },
    };
    let def = obj.get("default");
    let mut spec = SettingSpec {
        id,
        label,
        help,
        kind: SettingType::Toggle,
        scope,
        restart,
        default: J::Bool(false),
        store,
        place,
        preset_exempt,
        shown_if,
        hints,
        default_text,
        display_scale,
        legacy_id,
        renamed_from,
        native: NativeUse::default(),
    };
    match ty {
        "toggle" => {
            let d = match def {
                None => false,
                Some(d) => match d.as_bool() {
                    Some(d) => d,
                    None => return bad("its default is true or false".into()),
                },
            };
            spec.default = J::Bool(d);
        }
        "choice" => {
            let list = obj.get("options").and_then(J::as_array).filter(|l| (1..=OPTIONS_MAX).contains(&l.len()));
            let Some(list) = list else { return bad(format!("\"options\" is a list of 1 to {OPTIONS_MAX} labels")) };
            let mut options = Vec::with_capacity(list.len());
            for o in list {
                match o.as_str() {
                    Some(o) if text_ok(o, LABEL_MAX) => options.push(o.to_owned()),
                    _ => return bad(format!("an option is text of 1 to {LABEL_MAX} bytes, with no control character")),
                }
            }
            if let Some(twice) = super::twice(options.iter().map(String::as_str)) {
                let twice: String = twice.chars().take(80).collect();
                return bad(format!("the option \"{twice}\" twice"));
            }
            let n = options.len();
            if let Some(d) = def
                && !whole_in(d, 0.0, n as f64 - 1.0)
            {
                return bad(format!("its default is an option's index, 0 to {}", n - 1));
            }
            if !spec.hints.is_empty() && spec.hints.len() != n {
                return bad(format!("\"hints\" has one line an option: {n}"));
            }
            spec.default = J::from(def.and_then(J::as_f64).unwrap_or(0.0));
            spec.kind = SettingType::Choice { options };
        }
        "slider" | "number" => {
            let (lo, hi, step) = (obj.get("min"), obj.get("max"), obj.get("step"));
            if [lo, hi, step].into_iter().flatten().any(|v| !finite(v)) {
                return bad("\"min\", \"max\" and \"step\" are numbers".into());
            }
            let slider = ty == "slider";
            if slider && (lo.is_none() || hi.is_none()) {
                return bad("a slider has \"min\" and \"max\"".into());
            }
            let min = lo.and_then(J::as_f64);
            let max = hi.and_then(J::as_f64);
            if let (Some(a), Some(b)) = (min, max)
                && !(a < b || (!slider && a == b))
            {
                return bad("\"min\" is less than \"max\"".into());
            }
            let step = step.and_then(J::as_f64);
            if step.is_some_and(|s| s <= 0.0) {
                return bad("\"step\" is more than 0".into());
            }
            let step = step.unwrap_or(if slider { 1.0 } else { 0.0 });
            if slider && (max.unwrap_or(0.0) - min.unwrap_or(0.0)) / step > STEPS_MAX {
                return bad(format!("more than {} steps from \"min\" to \"max\"", STEPS_MAX as i64));
            }
            if def.is_some_and(|d| !finite(d)) {
                return bad("its default is a number".into());
            }
            spec.kind = if slider {
                SettingType::Slider { min: min.unwrap_or(0.0), max: max.unwrap_or(0.0), step, unit }
            } else {
                SettingType::Number { min, max, step, unit }
            };
            let d = def.and_then(J::as_f64).unwrap_or_else(|| min.unwrap_or(0.0));
            spec.default = J::from(d);
            if let Err(why) = value_ok(&spec, &spec.default) {
                let none = if def.is_some() { "" } else { " (none given: min, or 0)" };
                return bad(format!("its default{none} is not one of its values: {why}"));
            }
        }
        "text" => {
            let max_length = match obj.get("maxLength") {
                None => TEXT_DEFAULT,
                Some(m) if whole_in(m, 1.0, TEXT_MAX as f64) => m.as_f64().unwrap_or(0.0) as usize,
                Some(_) => return bad(format!("\"maxLength\" is 1 to {TEXT_MAX} (bytes)")),
            };
            let d = match def {
                None => String::new(),
                Some(d) => match d.as_str() {
                    Some(d) if setting_text_ok(d, max_length) => d.to_owned(),
                    _ => {
                        return bad(format!(
                            "its default is text of at most {max_length} bytes, with no control character"
                        ));
                    }
                },
            };
            spec.kind = SettingType::Text { max_length, secret };
            spec.default = J::String(d);
        }
        "keybind" => {
            spec.kind = SettingType::Keybind;
            let (key, pad) = match def {
                None => (None, None),
                Some(J::String(k)) => {
                    // ("F6": the key alone; a "pad" beside it, the controller's button or chord: settings.md)
                    if !key_ok(k) {
                        let k: String = k.chars().take(32).collect();
                        return bad(format!("its default \"{k}\" is not a key's name"));
                    }
                    let pad = match obj.get("pad") {
                        None | Some(J::Null) => None,
                        Some(J::String(p)) if pad_ok(p) => Some(p.clone()),
                        Some(_) => {
                            return bad(
                                "\"pad\" is a controller button or a chord joined with +, such as \"ZR\" or \"L+R\""
                                    .into(),
                            );
                        }
                    };
                    (Some(k.clone()), pad)
                }
                Some(d) => {
                    if let Err(why) = value_ok(&spec, d) {
                        return bad(format!("its default: {why}"));
                    }
                    let s = |k: &str| d.get(k).and_then(J::as_str).map(str::to_owned);
                    (s("key"), s("pad"))
                }
            };
            spec.default = keybind(key.as_deref(), pad.as_deref());
        }
        "binding" => {
            let flag = |f: &str| match obj.get(f) {
                None => Ok(false),
                Some(J::Bool(b)) => Ok(*b),
                Some(_) => Err(format!("{what}: \"{f}\" is true or false")),
            };
            spec.kind = SettingType::Binding { pad: flag("pad")?, toggle: flag("toggle")? };
            let d = def.cloned().unwrap_or(J::Bool(false));
            if let Err(why) = value_ok(&spec, &d) {
                return bad(format!("its default: {why}"));
            }
            if spec.store != Store::Options {
                return bad("a binding is kept in the options file (\"store\": \"options\")".into());
            }
            spec.default = d;
        }
        "button" => {
            if def.is_some() {
                return bad("a button has no default".into());
            }
            spec.kind = SettingType::Button;
            spec.default = J::Null;
        }
        _ => {
            // color
            spec.kind = SettingType::Color;
            let d = match def {
                None => "#ffffff".to_owned(),
                Some(d) => match d.as_str() {
                    Some(c) if color_ok(c) => c.to_ascii_lowercase(),
                    _ => return bad("its default is \"#rrggbb\"".into()),
                },
            };
            spec.default = J::String(d);
        }
    }
    spec.native = native_of(obj, system, &spec).map_err(|m| format!("{what}: {m}"))?;
    Ok(spec)
}

/// The fields of [`NativeUse`] (Longshot's own system mods only: a player's mod refused any of them).
fn native_of(obj: &serde_json::Map<String, J>, system: bool, spec: &SettingSpec) -> Result<NativeUse, String> {
    const FIELDS: [&str; 14] = [
        "abi",
        "needs",
        "choiceNeeds",
        "choicesFrom",
        "codec",
        "first",
        "shownIn",
        "verb",
        "confirm",
        "stopsAtEnds",
        "wraps",
        "commitOnRelease",
        "notPickable",
        "choiceTop",
    ];
    let mut n = NativeUse::default();
    if !system {
        return match FIELDS.iter().find(|f| obj.contains_key(**f)) {
            Some(f) => Err(format!("\"{f}\" is for Longshot's own built-in mods")),
            None => Ok(n),
        };
    }
    let choice = matches!(spec.kind, SettingType::Choice { .. });
    let text = |field: &str, max: usize| -> Result<Option<String>, String> {
        match obj.get(field) {
            None => Ok(None),
            Some(J::String(t)) if text_ok(t, max) => Ok(Some(t.clone())),
            Some(_) => Err(format!("\"{field}\" is text of 1 to {max} bytes")),
        }
    };
    let flag = |field: &str| -> Result<bool, String> {
        match obj.get(field) {
            None => Ok(false),
            Some(v) => v.as_bool().ok_or_else(|| format!("\"{field}\" is true or false")),
        }
    };
    if let Some(a) = obj.get("abi") {
        let list = a.as_array().ok_or("\"abi\" is a list of \"renderer\" and \"host\"")?;
        for r in list {
            let r = r.as_str().and_then(Reader::by_name).ok_or("\"abi\" is a list of \"renderer\" and \"host\"")?;
            if n.abi.contains(&r) {
                return Err(format!("\"abi\" names \"{}\" twice", r.name()));
            }
            n.abi.push(r);
        }
        if matches!(spec.kind, SettingType::Button) && !n.abi.is_empty() {
            return Err("a button has no value to read: no \"abi\"".into());
        }
    }
    let capability = |c: &str| crate::settings::decl::CAPABILITIES.contains(&c);
    n.needs = text("needs", 32)?;
    if let Some(c) = &n.needs
        && !capability(c)
    {
        return Err(format!("\"needs\" is one of {}", crate::settings::decl::CAPABILITIES.join(", ")));
    }
    if let Some(l) = obj.get("choiceNeeds") {
        let SettingType::Choice { options } = &spec.kind else { return Err("\"choiceNeeds\" is for a choice".into()) };
        let list = l.as_array().filter(|l| l.len() == options.len());
        let Some(list) = list else {
            return Err(format!("\"choiceNeeds\" has one entry an option: {}", options.len()));
        };
        for c in list {
            match c.as_str() {
                Some(c) if c.is_empty() || capability(c) => n.choice_needs.push(c.to_owned()),
                _ => return Err("a \"choiceNeeds\" entry is \"\" or a capability".into()),
            }
        }
    }
    n.choices_from = text("choicesFrom", 32)?;
    if let Some(c) = &n.choices_from {
        if !choice {
            return Err("\"choicesFrom\" is for a choice".into());
        }
        if !crate::settings::decl::CHOICE_LISTS.contains(&c.as_str()) {
            return Err(format!("\"choicesFrom\" is one of {}", crate::settings::decl::CHOICE_LISTS.join(", ")));
        }
    }
    if matches!(spec.kind, SettingType::Binding { .. }) {
        n.codec = Codec::Binding; // (its line is its toggle_<name>: a binding names no codec)
        if obj.contains_key("codec") {
            return Err("a binding's codec is its own: no \"codec\"".into());
        }
    }
    if let Some(c) = text("codec", 16)? {
        n.codec = Codec::by_name(&c)
            .filter(|c| *c != Codec::Binding)
            .ok_or("\"codec\" is int, size, device, monitor, mic, gpu, aspect, view or language")?;
        if !matches!(spec.store, Store::Options) && n.codec != Codec::View {
            return Err("\"codec\" is for a setting kept in the options file (\"store\": \"options\")".into());
        }
    }
    if let Some(f) = obj.get("first") {
        if !choice {
            return Err("\"first\" is for a choice".into());
        }
        n.first =
            f.as_i64().filter(|f| (-1000..=1000).contains(f)).ok_or("\"first\" is a whole number, -1000 to 1000")?;
    }
    if let Some(l) = obj.get("shownIn") {
        if spec.shown_if.is_none() {
            return Err("\"shownIn\" goes with a \"shownIf\"".into());
        }
        let list = l.as_array().filter(|l| (1..=OPTIONS_MAX).contains(&l.len()));
        let Some(list) = list else { return Err("\"shownIn\" is a list of 1 or more whole numbers".into()) };
        for v in list {
            n.shown_in.push(v.as_i64().ok_or("\"shownIn\" is a list of whole numbers")?);
        }
    }
    n.verb = text("verb", LABEL_MAX)?;
    n.confirm = text("confirm", HELP_MAX)?;
    if (n.verb.is_some() || n.confirm.is_some())
        && !matches!(spec.kind, SettingType::Button | SettingType::Choice { .. })
    {
        return Err("\"verb\" and \"confirm\" are for a button (or a choice with a press)".into());
    }
    n.stops_at_ends = flag("stopsAtEnds")?;
    n.wraps = flag("wraps")?;
    n.commit_on_release = flag("commitOnRelease")?;
    if n.wraps && n.stops_at_ends {
        return Err("\"wraps\" or \"stopsAtEnds\": one, not both".into());
    }
    if let Some(l) = obj.get("notPickable") {
        let SettingType::Choice { options } = &spec.kind else { return Err("\"notPickable\" is for a choice".into()) };
        let list = l.as_array().filter(|l| (1..options.len()).contains(&l.len()));
        let Some(list) = list else { return Err("\"notPickable\" is a list of some of its options' indexes".into()) };
        for v in list {
            let i = v.as_i64().filter(|i| usize::try_from(*i).is_ok_and(|i| i < options.len()));
            n.not_pickable.push(i.ok_or("\"notPickable\" is a list of its options' indexes")?);
        }
    }
    n.choice_top = text("choiceTop", 32)?;
    if let Some(c) = &n.choice_top {
        if !matches!(spec.kind, SettingType::Choice { .. } | SettingType::Slider { .. }) {
            return Err("\"choiceTop\" is for a choice or a slider".into());
        }
        if !crate::settings::decl::CHOICE_TOPS.contains(&c.as_str()) {
            return Err(format!("\"choiceTop\" is one of {}", crate::settings::decl::CHOICE_TOPS.join(", ")));
        }
    }
    Ok(n)
}

/// A keybind's value: `{"key": key or null, "pad": pad or null}`.
#[must_use]
pub fn keybind(key: Option<&str>, pad: Option<&str>) -> J {
    let mut m = serde_json::Map::new();
    m.insert("key".into(), key.map_or(J::Null, |k| J::String(k.to_owned())));
    m.insert("pad".into(), pad.map_or(J::Null, |p| J::String(p.to_owned())));
    J::Object(m)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_display_scale_is_a_sliders_or_a_numbers_with_its_decimals() {
        let read = |j: J| super::read(&j, false);
        let s = read(json!({"id": "m", "type": "slider", "min": 0, "max": 100, "label": "M", "displayScale": 0.1}))
            .unwrap();
        assert_eq!(s.display_scale, Some(0.1));
        assert_eq!(
            read(json!({"id": "n", "type": "number", "label": "N", "displayScale": 10})).unwrap().display_scale,
            Some(10.0)
        );
        for bad in [json!(0), json!(-1), json!(0.00001), json!(2e6), json!("0.1")] {
            assert!(
                read(json!({"id": "m", "type": "slider", "min": 0, "max": 1, "label": "M", "displayScale": bad}))
                    .is_err(),
                "{bad}"
            );
        }
        assert!(read(json!({"id": "t", "type": "toggle", "label": "T", "displayScale": 0.1})).is_err());
        assert_eq!([0.1, 0.25, 10.0, 1.0, 0.0001].map(scale_decimals), [Some(1), Some(2), Some(0), Some(0), Some(4)]);
        assert_eq!(scale_decimals(0.00001), None);
        assert_eq!(scaled_text(40.0, 0.1).as_deref(), Some("4.0"));
        assert_eq!(scaled_text(5.0, 0.01).as_deref(), Some("0.05"));
        assert_eq!(scaled_text(3.0, 10.0).as_deref(), Some("30"));
    }
    use serde_json::json;

    fn spec(x: J) -> Result<SettingSpec, String> {
        read(&x, false)
    }

    #[test]
    fn defaults_and_their_json() {
        let s =
            spec(json!({"id": "speed", "type": "slider", "label": "Speed", "min": 0, "max": 10, "step": 0.5})).unwrap();
        assert_eq!(s.default_json(), "0");
        assert!(value_ok(&s, &json!(2.5)).is_ok());
        assert!(value_ok(&s, &json!(2.4)).is_err());
        let c = spec(json!({"id": "tint", "type": "color", "label": "Tint", "default": "#ABCDEF"})).unwrap();
        assert_eq!(c.default_json(), "\"#abcdef\"");
        let k = spec(json!({"id": "go", "type": "keybind", "label": "Go", "default": "F6"})).unwrap();
        assert_eq!(k.default_json(), "{\"key\":\"F6\",\"pad\":null}");
        let t = spec(json!({"id": "name", "type": "text", "label": "Name", "default": "a\"b"})).unwrap();
        assert_eq!(t.default_json(), "\"a\\\"b\"");
        let n = spec(json!({"id": "n", "type": "number", "label": "N", "min": 1})).unwrap();
        assert_eq!(n.default_json(), "1", "min when no default is given");
    }

    #[test]
    fn refusals_name_the_setting() {
        let e = spec(json!({"id": "n", "type": "number", "label": "N", "min": 1, "max": 2, "default": 3})).unwrap_err();
        assert!(e.starts_with("\"n\": its default is not one of its values"), "{e}");
        assert!(spec(json!({"id": "t", "type": "toggle", "label": "T", "secret": true})).is_err());
        assert!(spec(json!({"id": "t", "type": "toggle", "label": "T", "options": []})).is_err());
    }

    #[test]
    fn any_mods_setting_may_say_its_place() {
        let at = json!({"id": "t", "type": "toggle", "label": "T",
                        "place": {"tab": "gameplay", "before": "bug_report", "order": 500}});
        let p = spec(at).expect("a player's mod's, as a built-in's").place.expect("its place");
        assert_eq!((&*p.tab, &*p.heading, p.order), ("gameplay", "", 500));
        assert_eq!((p.after, p.before.as_deref()), (None, Some("bug_report")));
        for bad in [
            json!({"section": "screen"}),
            json!({"tab": "graphics", "after": "a", "before": "b"}),
            json!({"tab": "graphics", "order": 1.5}),
            json!({"tab": "graphics", "row": 1}),
        ] {
            assert!(read(&json!({"id": "t", "type": "toggle", "label": "T", "place": bad}), true).is_err());
        }
        assert!(spec(json!({"id": "s", "type": "slider", "label": "S", "min": 0, "max": 100_000})).is_err());
    }

    #[test]
    fn a_setting_kept_in_the_options_file_and_its_rows_fields() {
        let s = spec(json!({"id": "crt_filter", "type": "choice", "label": "CRT", "options": ["Off", "On"],
                            "store": "options", "presetExempt": true, "hints": ["", "Yes."]}))
        .unwrap();
        assert_eq!((s.store, s.scope, s.preset_exempt), (Store::Options, SettingScope::Global, true));
        assert_eq!(s.hints, ["", "Yes."]);
        let r = spec(json!({"id": "no-clip_flight", "type": "toggle", "label": "F", "store": "run",
                            "shownIf": "system/cheats:cheats_on"}))
        .unwrap();
        assert_eq!((r.store, r.shown_if.as_deref()), (Store::Run, Some("system/cheats:cheats_on")));
        let d = spec(json!({"id": "fov", "type": "slider", "label": "F", "min": 50, "max": 150, "default": 100,
                            "defaultText": "100% (original)"}))
        .unwrap();
        assert_eq!((d.store, d.default_text.as_deref()), (Store::Profile, Some("100% (original)")));
        for bad in [
            json!({"id": "no-clip", "type": "toggle", "label": "T"}),
            json!({"id": "t", "type": "toggle", "label": "T", "store": "disk"}),
            json!({"id": "t", "type": "toggle", "label": "T", "store": "options", "scope": "save"}),
            json!({"id": "t", "type": "toggle", "label": "T", "hints": ["a"]}),
            json!({"id": "c", "type": "choice", "label": "C", "options": ["a", "b"], "hints": ["a"]}),
            json!({"id": "t", "type": "toggle", "label": "T", "defaultText": "x"}),
            json!({"id": "t", "type": "toggle", "label": "T", "presetExempt": 1}),
            json!({"id": "t", "type": "toggle", "label": "T", "shownIf": "Not an id"}),
            json!({"id": "t", "type": "toggle", "label": "T", "legacyId": 4}),
            json!({"id": "b", "type": "button", "label": "B"}),
        ] {
            assert!(spec(bad.clone()).is_err(), "{bad}");
        }
        let b = read(&json!({"id": "b", "type": "button", "label": "B", "legacyId": 4}), true).unwrap();
        assert_eq!((b.kind, b.default, b.legacy_id), (SettingType::Button, J::Null, Some(4)));
    }

    #[test]
    fn a_renamed_setting_names_its_old_ids() {
        let one = spec(json!({"id": "speed", "type": "toggle", "label": "S", "renamedFrom": "pace"})).unwrap();
        assert_eq!(one.renamed_from, ["pace"]);
        let two =
            spec(json!({"id": "speed", "type": "toggle", "label": "S", "renamedFrom": ["pace", "step"]})).unwrap();
        assert_eq!(two.renamed_from, ["pace", "step"]);
        for bad in [json!("speed"), json!(["pace", "pace"]), json!("Not an id"), json!(4), json!([1])] {
            let d = json!({"id": "speed", "type": "toggle", "label": "S", "renamedFrom": bad});
            assert!(spec(d.clone()).is_err(), "{d}");
        }
    }

    #[test]
    fn a_keybinds_pad_beside_its_key_is_its_default_chord() {
        // (settings.md: a default may be just a key's name, with "pad" beside it, a controller chord for its action)
        let k =
            spec(json!({ "id": "turbo", "type": "keybind", "label": "T", "default": "T", "pad": "zl+zr" })).unwrap();
        assert_eq!(k.default_json(), "{\"key\":\"T\",\"pad\":\"zl+zr\"}");
        let k = spec(json!({ "id": "m", "type": "keybind", "label": "M", "default": { "key": "F7", "pad": "L+R" } }));
        assert_eq!(k.unwrap().default_json(), "{\"key\":\"F7\",\"pad\":\"L+R\"}");
        let e =
            spec(json!({ "id": "t", "type": "keybind", "label": "T", "default": "T", "pad": "zl+home" })).unwrap_err();
        assert!(e.contains("a chord joined with +"), "{e}");
    }

    #[test]
    fn key_and_pad_names() {
        for k in ["A", "7", "F1", "F24", "Num5", "Space", "\\"] {
            assert!(key_ok(k), "{k}");
        }
        for k in ["F0", "F25", "a", "Num", "Esc"] {
            assert!(!key_ok(k), "{k}");
        }
        assert!(pad_ok("ZR") && !pad_ok("Home"));
        assert!(pad_ok("zl+zr") && pad_ok("minus+RS") && pad_ok("L+R") && !pad_ok("l+") && !pad_ok("q"));
        assert_eq!(pad_chord("l+R"), Some(1 << 4 | 1 << 5));
        assert_eq!(pad_chord("Up"), pad_chord("dpadUp"));
    }

    #[test]
    fn a_binding_is_the_controls_toggle_kept_in_its_toggle_line() {
        let b = read(
            &json!({"id": "bind_a", "type": "binding", "label": "A", "pad": true, "toggle": true, "store": "options"}),
            true,
        )
        .unwrap();
        assert_eq!(b.kind, SettingType::Binding { pad: true, toggle: true });
        assert_eq!((b.default.clone(), b.native.codec), (J::Bool(false), Codec::Binding));
        assert_eq!(b.native.codec.binding_line(&b.id).as_deref(), Some("toggle_a"));
        assert!(value_ok(&b, &J::Bool(true)).is_ok() && value_ok(&b, &J::from(1)).is_err());
        let keys = json!({"id": "bind_walk", "type": "binding", "label": "Walk", "store": "options", "default": true});
        assert!(read(&keys, true).unwrap_err().contains("no Toggle column"), "a control with no Toggle is off");
        let mine = json!({"id": "bind_x", "type": "binding", "label": "X", "store": "options"});
        assert!(read(&mine, false).unwrap_err().contains("built-in"), "a player's mod has none");
        let loose = json!({"id": "bind_x", "type": "binding", "label": "X"});
        assert!(read(&loose, true).unwrap_err().contains("options file"));
        let coded = json!({"id": "bind_x", "type": "binding", "label": "X", "store": "options", "codec": "int"});
        assert!(read(&coded, true).unwrap_err().contains("codec"));
        assert!(read(&json!({"id": "t", "type": "toggle", "label": "T", "toggle": true}), true).is_err());
    }

    #[test]
    fn an_absent_keybind_part_is_null() {
        // (a mod.toml cannot write null: leaving "pad" or "key" out says the same)
        let with = |d: J| spec(json!({"id": "m", "type": "keybind", "label": "M", "default": d})).unwrap().default;
        assert_eq!(with(json!({"key": "F7"})), with(json!({"key": "F7", "pad": null})));
        assert_eq!(with(json!({"pad": "L"})), with(json!({"key": null, "pad": "L"})));
        assert_eq!(with(json!({})), with(json!({"key": null, "pad": null})));
    }
}
