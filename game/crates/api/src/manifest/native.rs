//! A built-in Rust mod's `mod.json` (`game/mods/<name>/mod.json` beside its `Cargo.toml`), read into the
//! [`Manifest`] the loader takes. The native mods' registry (`longshot-game`'s build) embeds it, checks it with
//! [`parse`] when the game is built (a bad one fails the build, naming the mod and the error), and parses it once at
//! its first use; [`declares`] checks at compile time that the keys a mod's code reads are its manifest's.
//!
//! The file is in the player's format (`assets/modding/docs/manifest.md`): `id`, `name`, `version`, `description`,
//! `permissions`, `sites` (the hook sites its handlers use), `dependencies`, `settings` (with their `place`), and
//! `system` (`enabled`, `required`, `legacySwitch`), as [`super::parse`] reads them for a system mod: that reader checks
//! it first. Two things are a built-in Rust mod's alone:
//!
//! - `"rust": "<crate>"`, its code entry: the crate the game is built with. Every reader of files refuses it
//!   ([`super::parse`]): a mod's code is never Rust unless the build compiled it in.
//! - a setting's `"native"` object, what an Insert-menu row has that a mod's own setting has not: `store` (`"options"`,
//!   kept in `longshot_options.ini` under its id, or `"run"`, never kept; else its `scope`'s storage), `legacyId` (its
//!   old `HOS_OPT_*` number), `presetExempt`, `shownIf`, `defaultText` (a slider's default's own text) and `hints` (a
//!   choice's line of help per option). A setting may also be a `"button"` there.

use std::borrow::Cow;

use serde_json::{Map, Value as J};

use super::{ManifestError, Reader, setting};
use crate::mods::{Enabled, Manifest};
use crate::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// A built-in Rust mod's manifest, with what its `mod.json` says of its code.
#[derive(Debug, Clone, PartialEq)]
pub struct Native {
    /// The manifest the loader takes.
    pub manifest: Manifest,
    /// Its description.
    pub description: String,
    /// Its crate (`"rust"`).
    pub rust: String,
}

fn bad<T>(field: &'static str, message: impl Into<String>) -> Result<T, ManifestError> {
    Err(ManifestError { field, message: message.into() })
}

/// A string leaked once: a built-in manifest is parsed once and lives as long as the game.
fn leak(s: &str) -> &'static str {
    Box::leak(s.to_owned().into_boxed_str())
}

fn strs(root: &Map<String, J>, field: &'static str) -> Result<Vec<&'static str>, ManifestError> {
    match root.get(field) {
        None => Ok(Vec::new()),
        Some(J::Array(a)) => {
            a.iter().map(|v| v.as_str().map(leak).map_or_else(|| bad(field, "not a string"), Ok)).collect()
        }
        Some(_) => bad(field, "not an array"),
    }
}

/// A built-in Rust mod's `mod.json`, read and checked.
///
/// # Errors
///
/// Why it is refused: what the system mods' reader refuses, or a built-in field that is wrong.
pub fn parse(text: &str) -> Result<Native, ManifestError> {
    let root: J = match serde_json::from_str(text) {
        Ok(v) => v,
        Err(e) => return bad("", e.to_string()),
    };
    let Some(root) = root.as_object() else { return bad("", "the file is not a JSON object") };
    let rust = match root.get("rust").and_then(J::as_str) {
        Some(r) if !r.is_empty() && r.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'-') => {
            r.to_owned()
        }
        _ => return bad("rust", "a built-in Rust mod names its crate (a-z, 0-9 and -)"),
    };
    // (the player's format first, as the system mods' reader takes it: what is built-in alone left out)
    let mut player = root.clone();
    player.remove("rust");
    if let Some(J::Array(list)) = player.get_mut("settings") {
        list.retain(|s| s.get("type").and_then(J::as_str) != Some("button"));
        for s in list.iter_mut().filter_map(J::as_object_mut) {
            // (a row kept in the options file, or for the run, is keyed by its options line, which may hold a `-`
            // (`no-clip_flight`): the player's reader sees it with a `_`, this reader checks the line's own rule)
            let line = s.get("native").and_then(|n| n.get("store")).is_some();
            if let (true, Some(J::String(id))) = (line, s.get_mut("id")) {
                *id = id.replace('-', "_");
            }
            s.remove("native");
        }
    }
    let read = super::read(&player, Reader::System)?;
    if !read.id.starts_with("system/") {
        return bad("id", "a built-in mod's id is system/<name>");
    }
    let description = match root.get("description").and_then(J::as_str) {
        Some(d) if setting::text_ok(d, 1024) => d.to_owned(),
        _ => return bad("description", "text of 1 to 1024 bytes, with no control character"),
    };
    let (enabled, required, legacy_switch) = match &read.system {
        Some(s) => (if s.always { Enabled::Always } else { Enabled::WithMods }, s.required, s.legacy_switch.clone()),
        None => (Enabled::WithMods, false, None),
    };
    let mut settings = Vec::new();
    if let Some(J::Array(list)) = root.get("settings") {
        for s in list {
            settings.push(decl(s).map_err(|m| ManifestError { field: "settings", message: m })?);
        }
    }
    Ok(Native {
        manifest: Manifest {
            id: Cow::Owned(read.id),
            name: Cow::Owned(read.name),
            version: Cow::Owned(read.version.to_string()),
            permissions: Cow::Owned(strs(root, "permissions")?),
            sites: Cow::Owned(strs(root, "sites")?),
            settings: Cow::Owned(settings),
            enabled,
            required,
            legacy_switch: legacy_switch.map(Cow::Owned),
        },
        description,
        rust,
    })
}

/// Whether `json`, a built-in mod's `mod.json`, has a setting of id `key` (an `"id": "<key>"` pair; the top-level
/// id, `system/<name>`, is never a setting's key): for [`native_mod!`](crate::native_mod)'s compile-time check of the
/// keys its code reads.
#[must_use]
pub const fn declares(json: &str, key: &str) -> bool {
    const fn skip_ws(b: &[u8], mut i: usize) -> usize {
        while i < b.len() && matches!(b[i], b' ' | b'\t' | b'\n' | b'\r') {
            i += 1;
        }
        i
    }
    /// Whether `b` holds `lit` at `i`.
    const fn at(b: &[u8], i: usize, lit: &[u8]) -> bool {
        if i + lit.len() > b.len() {
            return false;
        }
        let mut k = 0;
        while k < lit.len() {
            if b[i + k] != lit[k] {
                return false;
            }
            k += 1;
        }
        true
    }
    let (b, key) = (json.as_bytes(), key.as_bytes());
    let mut i = 0;
    while i < b.len() {
        if at(b, i, b"\"id\"") {
            let mut j = skip_ws(b, i + 4);
            if j < b.len() && b[j] == b':' {
                j = skip_ws(b, j + 1);
                if j < b.len() && b[j] == b'"' && at(b, j + 1, key) && at(b, j + 1 + key.len(), b"\"") {
                    return true;
                }
            }
        }
        i += 1;
    }
    false
}

/// The keys of a manifest's settings, in its order.
#[must_use]
pub fn keys(m: &Manifest) -> Vec<&str> {
    m.settings.iter().map(|d| d.key.as_ref()).collect()
}

fn text(o: &Map<String, J>, field: &str) -> Option<Cow<'static, str>> {
    o.get(field).and_then(J::as_str).map(|s| Cow::Owned(s.to_owned()))
}

fn whole(o: &Map<String, J>, field: &str, id: &str) -> Result<i64, String> {
    o.get(field).and_then(J::as_i64).ok_or_else(|| format!("\"{id}\": \"{field}\" is a whole number"))
}

/// One setting of a built-in mod: the player's fields (checked already) and its `"native"` ones.
fn decl(x: &J) -> Result<SettingDecl, String> {
    let o = x.as_object().ok_or("an entry that is not an object")?;
    let id = o.get("id").and_then(J::as_str).ok_or("a setting without an id")?;
    if !id.bytes().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == b'_' || c == b'-') {
        return Err(format!("\"{id}\": a built-in mod's setting id is an options line's key (a-z, 0-9, _ and -)"));
    }
    let empty = Map::new();
    let n = match o.get("native") {
        None => &empty,
        Some(J::Object(n)) => n,
        Some(_) => return Err(format!("\"{id}\": \"native\" is an object")),
    };
    const NATIVE: [&str; 6] = ["store", "legacyId", "presetExempt", "shownIf", "defaultText", "hints"];
    if let Some(k) = n.keys().find(|k| !NATIVE.contains(&k.as_str())) {
        return Err(format!("\"{id}\": \"{k}\" is not a field of \"native\""));
    }
    let ty = o.get("type").and_then(J::as_str).unwrap_or("");
    let def = o.get("default");
    let hints: Vec<&'static str> = match n.get("hints") {
        None => Vec::new(),
        Some(J::Array(a)) => a.iter().filter_map(J::as_str).map(leak).collect(),
        Some(_) => return Err(format!("\"{id}\": \"hints\" is a list of texts")),
    };
    if !hints.is_empty() && ty != "choice" {
        return Err(format!("\"{id}\": \"hints\" is for a choice"));
    }
    let (kind, default) = match ty {
        "toggle" => (SettingKind::Toggle, SettingValue::Bool(def.and_then(J::as_bool).unwrap_or(false))),
        "choice" => {
            let choices: Vec<&'static str> =
                o.get("options").and_then(J::as_array).into_iter().flatten().filter_map(J::as_str).map(leak).collect();
            if !hints.is_empty() && hints.len() != choices.len() {
                return Err(format!("\"{id}\": \"hints\" has one line per option"));
            }
            let d = def.and_then(J::as_i64).unwrap_or(0);
            (SettingKind::Choice { choices: Cow::Owned(choices), hints: Cow::Owned(hints) }, SettingValue::Int(d))
        }
        "slider" => {
            let (lo, hi) = (whole(o, "min", id)?, whole(o, "max", id)?);
            let step = if o.contains_key("step") { whole(o, "step", id)? } else { 1 };
            let d = match def {
                None => lo,
                Some(_) => whole(o, "default", id)?,
            };
            (SettingKind::Slider { lo, hi, step }, SettingValue::Int(d))
        }
        "number" => {
            let f = |k: &str| o.get(k).and_then(J::as_f64);
            let (Some(lo), Some(hi)) = (f("min"), f("max")) else {
                return Err(format!("\"{id}\": a built-in mod's number has \"min\" and \"max\""));
            };
            (
                SettingKind::Number { lo, hi, step: f("step").unwrap_or(0.0) },
                SettingValue::Number(f("default").unwrap_or(lo)),
            )
        }
        "text" => {
            let max = o
                .get("maxLength")
                .and_then(J::as_u64)
                .and_then(|m| usize::try_from(m).ok())
                .unwrap_or(setting::TEXT_DEFAULT);
            (SettingKind::Text { max }, SettingValue::Text(def.and_then(J::as_str).unwrap_or("").to_owned()))
        }
        "color" => (SettingKind::Color, SettingValue::Text(def.and_then(J::as_str).unwrap_or("#000000").to_owned())),
        "keybind" => {
            let part = |k: &str| match def {
                Some(J::String(s)) if k == "key" => Some(s.clone()),
                Some(J::Object(d)) => d.get(k).and_then(J::as_str).map(str::to_owned),
                _ => None,
            };
            (SettingKind::Keybind, SettingValue::Keybind { key: part("key"), pad: part("pad") })
        }
        "button" => {
            if def.is_some() {
                return Err(format!("\"{id}\": a button has no default"));
            }
            (SettingKind::Button, SettingValue::None)
        }
        _ => return Err(format!("\"{id}\": \"type\" is not one a built-in mod's setting has")),
    };
    let scope = o.get("scope").and_then(J::as_str).unwrap_or("profile");
    let store = match (n.get("store").map(J::as_str), scope) {
        (Some(Some("options")), _) => Store::Options,
        (Some(Some("run")), _) => Store::Run,
        (Some(_), _) => return Err(format!("\"{id}\": \"store\" is \"options\" or \"run\"")),
        (None, "global") => Store::Global,
        (None, "save") => Store::Save,
        (None, _) => Store::Profile,
    };
    let flag = |k: &str| -> Result<bool, String> {
        match n.get(k) {
            None => Ok(false),
            Some(v) => v.as_bool().ok_or_else(|| format!("\"{id}\": \"{k}\" is true or false")),
        }
    };
    let legacy_id = match n.get("legacyId") {
        None => None,
        Some(v) => Some(
            v.as_u64()
                .and_then(|v| u16::try_from(v).ok())
                .ok_or_else(|| format!("\"{id}\": \"legacyId\" is an option's old number, 0 to 65535"))?,
        ),
    };
    let format = Format { unit: text(o, "unit").unwrap_or(Cow::Borrowed("")), default_text: text(n, "defaultText") };
    let section = match o.get("place") {
        // (checked by the system mods' reader; a button's, which that reader does not see, the same way)
        Some(p) => setting::place_of(p).map_err(|m| format!("\"{id}\": \"place\": {m}"))?,
        None => Section { tab: Cow::Borrowed("mods"), heading: Cow::Borrowed(""), order: 0, after: None, before: None },
    };
    Ok(SettingDecl {
        key: Cow::Owned(id.to_owned()),
        kind,
        default,
        label: text(o, "label").unwrap_or(Cow::Borrowed("")),
        help: text(o, "help").unwrap_or(Cow::Borrowed("")),
        section,
        restart: o.get("restart").and_then(J::as_bool).unwrap_or(false),
        preset_exempt: flag("presetExempt")?,
        store,
        legacy_id,
        shown_if: text(n, "shownIf"),
        format,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const ONE: &str = r#"{
        "id": "system/t", "name": "T", "version": "1.2.3", "description": "A test mod.", "api": "0.1", "rust": "sysmod-t",
        "permissions": ["hooks.unsafe"], "sites": ["camera.lens"],
        "system": { "enabled": "always" },
        "settings": [
            { "id": "field_of_view", "type": "slider", "label": "Field of view", "help": "Wider.", "min": 50,
              "max": 150, "step": 5, "default": 100, "unit": "%",
              "place": { "tab": "gameplay", "before": "bug_report", "order": 310 },
              "native": { "store": "options", "legacyId": 51, "presetExempt": true, "defaultText": "100% (original)" } },
            { "id": "no-clip_mode", "type": "choice", "label": "Mode", "options": ["Off", "On"], "default": 1,
              "native": { "store": "run", "hints": ["", "Yes."], "shownIf": "field_of_view" } },
            { "id": "reset", "type": "button", "label": "Reset", "place": { "tab": "graphics", "order": 70 } }
        ]
    }"#;

    #[test]
    fn a_built_in_manifest_reads_into_the_loaders() {
        let n = parse(ONE).unwrap();
        let m = &n.manifest;
        assert_eq!((n.rust.as_str(), n.description.as_str()), ("sysmod-t", "A test mod."));
        assert_eq!((m.id.as_ref(), m.version.as_ref(), m.enabled), ("system/t", "1.2.3", Enabled::Always));
        assert_eq!(m.sites.as_ref(), ["camera.lens"]);
        assert_eq!(keys(m), ["field_of_view", "no-clip_mode", "reset"]);
        let fov = &m.settings[0];
        assert_eq!(fov.kind, SettingKind::Slider { lo: 50, hi: 150, step: 5 });
        assert_eq!((fov.default.clone(), fov.store, fov.legacy_id), (SettingValue::Int(100), Store::Options, Some(51)));
        assert!(fov.preset_exempt);
        assert_eq!(fov.format.text("100", true), "100% (original)");
        assert_eq!((fov.section.tab.as_ref(), fov.section.order), ("gameplay", 310));
        assert_eq!(fov.section.before.as_deref(), Some("bug_report"));
        let mode = &m.settings[1];
        assert_eq!(
            (mode.store, mode.shown_if.as_deref(), mode.section.tab.as_ref()),
            (Store::Run, Some("field_of_view"), "mods")
        );
        assert!(matches!(&mode.kind, SettingKind::Choice { hints, .. } if hints[1] == "Yes."));
        assert_eq!(m.settings[2].kind, SettingKind::Button);
    }

    #[test]
    fn what_a_built_in_manifest_may_not_say() {
        let with = |from: &str, to: &str| parse(&ONE.replacen(from, to, 1)).map(|_| ()).unwrap_err().field;
        assert_eq!(with(r#""rust": "sysmod-t","#, ""), "rust");
        assert_eq!(with(r#""system/t""#, r#""me/t""#), "id");
        assert_eq!(with(r#""legacyId": 51"#, r#""legacyId": 70000"#), "settings");
        assert_eq!(with(r#""presetExempt""#, r#""bogus""#), "settings");
        assert_eq!(with(r#""hints": ["", "Yes."]"#, r#""hints": ["x"]"#), "settings");
        // (the player's format is the system mods' reader's: a setting it refuses is refused here)
        assert_eq!(with(r#""min": 50"#, r#""min": 500"#), "settings");
    }

    #[test]
    fn rust_code_is_refused_by_every_reader_of_files() {
        let text = br#"{"id": "me/t", "name": "T", "version": "1.0.0", "rust": "sysmod-t"}"#;
        for reader in [Reader::Player, Reader::Builtin, Reader::System] {
            assert_eq!(super::super::parse(text, reader).unwrap_err().field, "rust", "{reader:?}");
        }
    }

    #[test]
    fn declares_finds_a_settings_id_alone() {
        assert!(declares(ONE, "field_of_view"));
        assert!(declares(ONE, "no-clip_mode"));
        assert!(declares(ONE, "reset"));
        assert!(!declares(ONE, "field"), "a whole id, not its start");
        assert!(!declares(ONE, "Field of view"), "a label is no id");
        assert!(declares(r#"{"settings":[{"id"  :"a"}]}"#, "a"));
    }
}
