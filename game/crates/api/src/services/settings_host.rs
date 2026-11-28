//! `longshot/settings-host`: the game's settings for the system mod that draws the Insert menu (`system/menu`,
//! TypeScript), which lays them out itself (its tabs, pages, headings and order, by key): the declarations, each row's
//! state and its values' texts, the player's changes made by key, and the renderer's status (its questions, the
//! microphone test's levels). Data only: the mod draws everything. Its permission, `settings.host`, is a system mod's
//! alone (`docs/dev/reference/settings-declarations.md`).
//!
//! #2434 step f: every declaration, row state, text and change is the settings service's (every setting with a place:
//! Longshot's own area mods' and any mod's). What only this PC knows comes from the renderer's capabilities
//! (`host_sys::settings_link`): the lists a choice goes on with (`choicesFrom`), a row a capability hides (`needs`), the
//! settings locked here and why, an upscaler's reason. The renderer's buttons are pressed through its typed action; the
//! Play recording page is the host's recordings (`super::recordings`), the Controls grid the host's bindings.
//!
//! A change settles its Promise at once; the engine hands it to the mod at the next acquire phase. `changed` fires when
//! the declarations' generation moves on or the menu opens or closes.

use std::sync::Arc;

use game_sites::MainThread;
use host_sys::bindings as hb;
use host_sys::bindings::slot as bind;
use host_sys::settings_link as link;

use super::menu_flow::{Effect, Target};
use serde_json::{Value as J, json};

use crate::settings::{AREA_MODS, MenuRow, SettingKind, SettingValue};
use host_sys::settings_link::LsCapabilities;

use crate::bindings::{SettingsHostApi, SettingsHostChanged};
use crate::call::{CallCx, Promise};
use crate::error::{ApiError, ApiResult};
use crate::script::ScriptHost;
use crate::value::{Json, ToValue, Value};

use super::Services;
use super::renderer_lines as lines;

/// The renderer's option that says the Insert menu is open (`MkwVkRenderer.option` 1).
pub const MENU_OPEN: i32 = 1;
/// Keys or values one call takes, at most.
pub const KEYS_MAX: usize = 4096;
/// A text row's text, at most.
pub const TEXT_MAX: usize = 4096;

/// What the service remembers between frames: what `changed` last said, the Play recording page's state and the
/// menu's questions.
#[derive(Debug, Default)]
pub(crate) struct SettingsHostService {
    told: Option<(u64, bool)>,
    /// The page last told to the renderer ([`tell_page`]).
    page_told: Option<String>,
    /// The Play recording page's (the host's input recordings).
    recordings: super::recordings::Recordings,
    /// The menu's questions, the game's own: the Output resolution's preview and the restart asked at the close.
    flow: super::menu_flow::MenuFlow,
}

/// The settings service's rows the menu shows: each with a place in the Insert menu (a mod's page of the Mods tab is
/// the Mods tab's).
fn placed(r: &MenuRow) -> bool {
    r.section.tab != "mods"
}

/// The declarations' generation: the settings service's declarations' (a mod that started or stopped), moved on by the
/// renderer's capabilities' (a list that grew, a card chosen) and by the menu's language (the menu's texts made again
/// in it), so the mod reads them again when any changes.
fn generation_of(rows: &[MenuRow]) -> u64 {
    use std::hash::{Hash, Hasher};
    // (the rows' list is swapped whole when one changes: its hash kept by its address and length, worked out again only
    // for a new one, not each frame)
    static KEPT: std::sync::Mutex<(usize, usize, u64)> = std::sync::Mutex::new((0, 0, 0));
    let at = (rows.as_ptr() as usize, rows.len());
    let mut kept = KEPT.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    if (kept.0, kept.1) != at || kept.2 == 0 {
        let mut h = std::collections::hash_map::DefaultHasher::new();
        for r in rows.iter().filter(|r| placed(r)) {
            (&r.mod_id, &r.key, &r.label, kind_name_of(&r.kind)).hash(&mut h);
        }
        *kept = (at.0, at.1, h.finish() | 1);
    }
    let h = kept.2;
    drop(kept);
    let caps = link::capabilities().map_or(0, |c| c.generation.wrapping_add(1));
    // (none said, or no status yet: 0, so a status that comes or goes with no language moves nothing)
    let lang = link::status().map(|s| s.menu_lang()).filter(|l| !l.is_empty()).map_or(0, |l| {
        let mut h = std::collections::hash_map::DefaultHasher::new();
        l.hash(&mut h);
        h.finish()
    });
    // (a whole number JavaScript holds exactly: below 2^53)
    (caps.wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ h ^ lang.rotate_left(17)) & ((1 << 53) - 1) | 1
}

/// A service row's kind as `SettingsHostDecl.kind` says it.
fn kind_name_of(k: &SettingKind) -> &'static str {
    match k {
        SettingKind::Toggle => "toggle",
        SettingKind::Choice { .. } => "choice",
        SettingKind::Slider { .. } | SettingKind::Number { .. } => "slider",
        SettingKind::Text { .. } | SettingKind::Color | SettingKind::Keybind => "text",
        SettingKind::Button => "button",
        SettingKind::Binding { .. } => "binding",
    }
}

thread_local! {
    /// How often the menu read the settings on this thread, `[decls, rows, texts]` (a row each, a value each): the
    /// menu's cost tests'.
    static READS: std::cell::Cell<[u64; 3]> = const { std::cell::Cell::new([0; 3]) };
}

/// [`READS`] now.
#[must_use]
pub fn reads() -> [u64; 3] {
    READS.with(std::cell::Cell::get)
}

/// [`READS`] back to none: a new game of the fake game's (each test counts its own reads).
pub fn reset_reads() {
    READS.with(|r| r.set([0; 3]));
}

fn read_count(which: usize, n: usize) {
    READS.with(|r| {
        let mut v = r.get();
        if let Some(x) = v.get_mut(which) {
            *x = x.saturating_add(u64::try_from(n).unwrap_or(u64::MAX));
        }
        r.set(v);
    });
}

/// The sliders whose values' texts are words of the game's (`service_text`), not the number and its unit.
const VALUE_TEXT_ROWS: [&str; 2] = ["pad_speaker_sync", "dlss5_skin"];

/// Dynamic resolution's key: a view of the Render resolution and the Upscaler, set through the options file.
const DYNAMIC_RESOLUTION: &str = "dynamic_resolution";

/// Test vibration's cell by the renderer's vibration status (`LsRendererStatus.vibration`, `host/vibration.h`).
const VIBRATION_CELLS: [&str; 13] = [
    "No controller",
    "Off",
    "Motors",
    "HD rumble",
    "Fine haptics (cable)",
    "Fine haptics (Bluetooth)",
    "Four motors",
    "HD rumble (RenHDrum)",
    "Motors: no sound card",
    "Motors: no RenHDrum",
    "Motors (Bluetooth)",
    "Grips (RenHDrum)",
    "Motors: sandbox",
];

/// Its line, the same in words.
const VIBRATION_WHY: [&str; 13] = [
    "No controller is connected.",
    "Vibration is Off.",
    "Its two motors play the game's vibration.",
    "Its own HD rumble plays the game's vibration as it is.",
    "Its voice coils play the game's fine vibration, through its USB cable.",
    "Its voice coils play the game's fine vibration over Bluetooth.",
    "All four of its motors play, the triggers' too.",
    "RenHDrum makes its HD rumble.",
    "Its fine haptics play through the sound card it has on a USB cable, which was not found: its motors play \
     meanwhile.",
    "Its fine haptics need RenHDrum beside the game (renhdrum.dll, or renhdrum.so on Linux), which is not there: its \
     motors play.",
    "Its Bluetooth connection can't be written to here, so its motors play; on a USB cable, its voice coils play the \
     game's fine vibration.",
    "Its grips play the game's fine vibration. Experimental: made from one person's measurements of the controller.",
    "The Windows sandbox supports ordinary motor vibration only.",
];

/// A literal text (`{ key, vars }` with no values): its own key, translated by the menu mod.
#[must_use]
pub fn text_json(text: &str) -> J {
    json!({ "key": text, "vars": [] })
}

/// A name that is no text to translate (a monitor's, a device's): shown as it is.
fn name_json(name: &str) -> J {
    json!({ "key": "%s", "vars": [name] })
}

/// An output size's choice as the old row named it: the picture it makes (the Aspect ratio's widening), `(native)` the
/// monitor's own, `(reduced)` the game's reduced one.
fn size_json(z: &host_sys::settings_link::LsSize) -> J {
    let (w, h) = if z.picture_w != 0 { (z.picture_w, z.picture_h) } else { (z.w, z.h) };
    let key = if z.native != 0 {
        "%ux%u (native)"
    } else if z.reduced != 0 {
        "%ux%u (reduced)"
    } else {
        "%ux%u"
    };
    json!({ "key": key, "vars": [w, h] })
}

/// The choices a row's own go on with (`choicesFrom`), from this PC's capabilities; none for a list they do not carry.
fn list_choices(list: &str, caps: Option<&LsCapabilities>) -> Vec<J> {
    let Some(c) = caps else { return Vec::new() };
    match list {
        "outputSizes" => c.sizes().iter().map(size_json).collect(),
        "monitors" => c.monitors().iter().map(|n| name_json(n)).collect(),
        "gpus" => c.gpus().iter().enumerate().map(|(i, n)| lines::gpu_choice(i, n)).collect(),
        "audioOutputs" => c.outputs().iter().map(|n| name_json(n)).collect(),
        "microphones" => c.mics().iter().map(|n| name_json(n)).collect(),
        "reshadePresets" => c.reshade_files().iter().map(|n| name_json(n)).collect(),
        // (a shape, "21:9"; the monitor's own named so, as the Aspect ratio row named it; "" its shape not known)
        "aspects" => c
            .aspects()
            .into_iter()
            .map(|(shape, own)| match (shape.is_empty(), own) {
                (true, _) => text_json("Monitor's shape"),
                (false, true) => json!({ "key": "%s (monitor's)", "vars": [shape] }),
                (false, false) => name_json(&shape),
            })
            .collect(),
        // (each language by its own name: never translated)
        "menuLanguages" => c.menu_langs().iter().map(|n| name_json(n)).collect(),
        "gameLanguages" => c.game_langs().iter().map(|n| name_json(n)).collect(),
        "nfcTags" => c.nfc_tags().iter().map(|n| name_json(n)).collect(),
        _ => Vec::new(),
    }
}

/// The choices `list` (a row's `choicesFrom`) goes on with now, each as its English text (`"%ux%u"` with its numbers):
/// the control bridge's rows (longshot-game's menu.rs), which name a choice by its text.
#[must_use]
pub fn list_choice_texts(list: &str) -> Vec<String> {
    list_choices(list, link::capabilities().as_ref()).iter().map(plain_text).collect()
}

/// A text value (`{"key", "vars"}`) with its `%s`, `%u` and `%d` filled in from its vars, in order; `%%` a `%`.
fn plain_text(t: &J) -> String {
    let key = t.get("key").and_then(J::as_str).unwrap_or("");
    let mut vars = t.get("vars").and_then(J::as_array).into_iter().flatten();
    let mut out = String::with_capacity(key.len() + 8);
    let mut chars = key.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '%' {
            match chars.peek() {
                Some('s' | 'u' | 'd') => {
                    chars.next();
                    match vars.next() {
                        Some(J::String(s)) => out.push_str(s),
                        Some(v) => out.push_str(&v.to_string()),
                        None => {}
                    }
                    continue;
                }
                Some('%') => {
                    chars.next();
                    out.push('%');
                    continue;
                }
                _ => {}
            }
        }
        out.push(c);
    }
    out
}

/// A row's choices, its own then its list's, then the chosen device while it is not connected (its last entry).
fn choices_of(r: &MenuRow, caps: Option<&LsCapabilities>) -> Vec<J> {
    let SettingKind::Choice { choices, .. } = &r.kind else { return Vec::new() };
    let mut out: Vec<J> = choices.iter().map(|c| text_json(c)).collect();
    if let Some(list) = &r.native.choices_from {
        out.extend(list_choices(list, caps));
        if let Some(missing) = link::status().as_ref().and_then(|s| missing_choice(list, s)) {
            out.push(missing);
        }
    }
    out
}

/// The chosen device of `list` while it is not connected, as the old rows named it, `None` while it is.
fn missing_choice(list: &str, s: &link::LsRendererStatus) -> Option<J> {
    let (bit, name, fallback) = match list {
        "audioOutputs" => (link::ROW_OUTPUT_MISSING, &s.audio_output_device_name[..], Some("Selected output")),
        "monitors" => (link::ROW_MONITOR_MISSING, &s.fullscreen_monitor_name[..], Some("Selected monitor")),
        "microphones" => (link::ROW_MIC_MISSING, &s.microphone_device[..], None),
        _ => return None,
    };
    (s.row_bits & bit != 0).then(|| lines::not_connected(&link::c_text(name), fallback))
}

/// A row's whole number as the options file and the menu hold it.
fn int_of_value(v: &SettingValue) -> i64 {
    match v {
        SettingValue::Bool(b) => i64::from(*b),
        SettingValue::Int(i) => *i,
        #[allow(clippy::cast_possible_truncation, reason = "a row's number, far within i64")]
        SettingValue::Number(n) => n.round() as i64,
        _ => 0,
    }
}

/// A service row's whole-number range, step and default as the options file holds them (a choice's `first` plus its
/// index): `(lo, hi, step, default)`. A choice's `n` is how many choices it has (its list's too).
fn numbers_of(r: &MenuRow, n: usize) -> (i64, i64, i64, i64) {
    let first = r.native.first;
    let int = int_of_value;
    match &r.kind {
        SettingKind::Toggle => (0, 1, 1, int(&r.default)),
        SettingKind::Choice { .. } => {
            let n = i64::try_from(n).unwrap_or(i64::MAX).saturating_sub(1).max(0);
            (first, first.saturating_add(n), 1, first.saturating_add(int(&r.default)))
        }
        SettingKind::Slider { lo, hi, step } => (*lo, *hi, (*step).max(1), int(&r.default)),
        #[allow(clippy::cast_possible_truncation, reason = "a row's number, far within i64")]
        SettingKind::Number { lo, hi, step } => {
            (lo.round() as i64, hi.round() as i64, (step.round() as i64).max(1), int(&r.default))
        }
        // (a binding's gamepad inputs: none, then each of the host's)
        SettingKind::Binding { .. } => (-1, i64::from(hb::PAD_N) - 1, 1, 1),
        _ => (0, 0, 1, 0),
    }
}

/// A settings service's row as the mod reads its declaration (`caps`: the lists its choices go on with).
#[must_use]
pub fn service_decl_json(r: &MenuRow, caps: Option<&LsCapabilities>) -> J {
    let choices = choices_of(r, caps);
    let (lo, hi, step, default) = numbers_of(r, choices.len());
    let hi = top_in(r, caps).map_or(hi, |t| hi.min(t).max(lo));
    let unit = match &r.kind {
        // (a row whose values' texts are the game's own words: none, so the menu asks for them, `texts`)
        SettingKind::Slider { .. } if VALUE_TEXT_ROWS.contains(&r.key.as_str()) => None,
        SettingKind::Slider { .. } | SettingKind::Number { .. } => Some(r.format.unit.to_string()),
        _ => None,
    };
    let text_of = |t: &Option<String>| text_json(t.as_deref().unwrap_or(""));
    let confirm = r.native.confirm.as_deref().unwrap_or("");
    let hints = matches!(&r.kind, SettingKind::Choice { hints, .. } if !hints.is_empty()) || r.restart;
    json!({
        "key": r.key, "page": r.section.tab, "section": r.section.heading, "kind": kind_name_of(&r.kind),
        "label": text_json(&r.label), "help": text_json(&r.help), "lo": lo, "hi": hi, "step": step, "default": default,
        "choices": choices, "opens": "", "verb": text_of(&r.native.verb), "confirm": text_json(confirm), "unit": unit,
        "displayScale": r.format.scale,
        "mod": r.mod_id, "after": r.section.after, "before": r.section.before, "order": r.section.order,
        "notPickable": r.native.not_pickable,
        "flags": {
            "restart": r.restart, "presetExempt": r.preset_exempt, "stopsAtEnds": r.native.stops_at_ends,
            "wraps": r.native.wraps, "commitOnRelease": r.native.commit_on_release, "hints": hints,
            "game": !AREA_MODS.contains(&r.mod_id.as_str()), "live": false,
        },
    })
}

/// The top a row's values stop at on this PC (`"choiceTop"`), `None` for none.
fn top_of(r: &MenuRow) -> Option<i64> {
    r.native.choice_top.as_ref()?;
    top_in(r, link::capabilities().as_ref())
}

/// [`top_of`] from capabilities read already (the declarations' read: one capabilities read for all its rows).
fn top_in(r: &MenuRow, caps: Option<&LsCapabilities>) -> Option<i64> {
    let name = r.native.choice_top.as_deref()?;
    let most = caps.map_or(0, |c| i64::from(c.dlss_fg_most));
    crate::settings::decl::choice_top(name, most)
}

/// Whether a row takes `v` from a set: not one of its values shown only (`"notPickable"`), nor past its top.
fn pickable(r: &MenuRow, v: i64) -> bool {
    !r.native.not_pickable.contains(&v) && top_of(r).is_none_or(|t| v <= t)
}

/// The declarations `decls` answers: the settings service's placed rows, then the Play recording page's, each whose key
/// is one of `keys` or whose page is one of `pages`, in that order, their fields at their defaults left out ([`sparse`]).
fn read_decls(rows: &[MenuRow], keys: &[String], pages: &[String]) -> J {
    let wanted = |key: &str, page: &str| keys.iter().any(|k| k == key) || pages.iter().any(|p| p == page);
    let caps = link::capabilities();
    let mut list: Vec<J> = rows
        .iter()
        .filter(|r| placed(r) && wanted(&r.key, &r.section.tab))
        .map(|r| sparse(service_decl_json(r, caps.as_ref())))
        .collect();
    list.extend(
        super::recordings::decls()
            .into_iter()
            .filter(|d| wanted(d["key"].as_str().unwrap_or(""), d["page"].as_str().unwrap_or("")))
            .map(sparse),
    );
    J::Array(list)
}

/// A declaration with each field at its default left out, as `SettingsHostDecl` says them (`section` `""`, `lo` 0,
/// `hi` 0, `step` 1, `default` 0, `choices` and `notPickable` empty, `opens` `""`, `unit`, `displayScale`, `after`,
/// `before` null, `order` 0, `help`, `verb`, `confirm` the empty text, each flag false); a text's `vars` when empty.
#[must_use]
pub fn sparse(mut d: J) -> J {
    fn bare_text(t: &mut J) {
        if let Some(o) = t.as_object_mut()
            && o.get("vars").and_then(J::as_array).is_some_and(Vec::is_empty)
        {
            o.remove("vars");
        }
    }
    let Some(o) = d.as_object_mut() else { return d };
    let empty_text = |v: &J| {
        v.get("key").and_then(J::as_str) == Some("")
            && v.get("vars").is_none_or(|x| x.as_array().is_some_and(Vec::is_empty))
    };
    o.retain(|k, v| match k.as_str() {
        "section" | "opens" => v.as_str() != Some(""),
        "lo" | "hi" | "default" | "order" => v.as_f64() != Some(0.0),
        "step" => v.as_f64() != Some(1.0),
        "choices" | "notPickable" => v.as_array().is_none_or(|a| !a.is_empty()),
        "unit" | "displayScale" | "after" | "before" => !v.is_null(),
        "help" | "verb" | "confirm" => !empty_text(v),
        _ => true,
    });
    if let Some(f) = o.get_mut("flags").and_then(J::as_object_mut) {
        f.retain(|_, v| v.as_bool() != Some(false));
    }
    if o.get("flags").and_then(J::as_object).is_some_and(serde_json::Map::is_empty) {
        o.remove("flags");
    }
    for k in ["label", "help", "verb", "confirm"] {
        if let Some(t) = o.get_mut(k) {
            bare_text(t);
        }
    }
    if let Some(cs) = o.get_mut("choices").and_then(J::as_array_mut) {
        cs.iter_mut().for_each(bare_text);
    }
    d
}

/// A list argument of strings, at most [`KEYS_MAX`].
fn strings_of(v: &Json, what: &str) -> ApiResult<Vec<String>> {
    list_of(v, what)?
        .into_iter()
        .map(|k| match k {
            J::String(s) => Ok(s),
            _ => Err(ApiError::argument(format!("{what}: each a string"))),
        })
        .collect()
}

/// A change of a row its mod locked, refused: why, as its row says.
fn locked(r: &MenuRow) -> ApiError {
    ApiError::settings_host("locked", r.locked.clone())
}

/// A list argument of strings or numbers, at most [`KEYS_MAX`].
fn list_of(v: &Json, what: &str) -> ApiResult<Vec<J>> {
    match v.to_value()? {
        J::Array(a) if a.len() <= KEYS_MAX => Ok(a),
        J::Array(a) => Err(ApiError::argument(format!("{what}: {} of them, at most {KEYS_MAX}", a.len()))),
        _ => Err(ApiError::argument(format!("{what}: a list"))),
    }
}

/// A value from a number the mod gave (a whole number in `i32`).
fn int_of(v: &J) -> Option<i32> {
    v.as_i64().and_then(|n| i32::try_from(n).ok())
}

/// A renderer's answer to a set as the Promise settles.
fn settle_set(r: i32, key: &str, promise: Promise) {
    match r {
        1 => promise.resolve(Value::Bool(true)),
        0 => promise.reject(ApiError::settings_host("unknown_row", format!("The menu has no row \"{key}\"."))),
        -1 => promise.reject(ApiError::settings_host("fixed", "This setting is fixed on this PC.")),
        -3 => promise.reject(ApiError::settings_host("taken", "Another control uses that input: ask first.")),
        _ => promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value.")),
    }
}

/// An input of a binding's slot as the renderer's code: a gamepad's by its code, a key by its name, the toggle 0 or 1;
/// `Ok(None)` clears the slot.
fn input_code(slot: i64, input: &Json) -> ApiResult<(u16, Option<u16>)> {
    let slot = u16::try_from(slot)
        .ok()
        .filter(|s| *s <= bind::TOGGLE)
        .ok_or_else(|| ApiError::argument(format!("slot {slot}: 0 to {}", bind::TOGGLE)))?;
    let code = match input.to_value()? {
        J::Null => None,
        J::String(name) if bind::KEY.contains(&slot) => {
            let vk = host_sys::input::key_vk(&name)
                .and_then(|v| u16::try_from(v).ok())
                .ok_or_else(|| ApiError::argument(format!("{name:?} is no key's name (a Keybind's: \"F6\", \"A\")")))?;
            Some(vk)
        }
        J::Bool(on) if slot == bind::TOGGLE => Some(u16::from(on)),
        J::Number(n) if !bind::KEY.contains(&slot) => Some(
            n.as_u64()
                .and_then(|c| u16::try_from(c).ok())
                .filter(|c| *c != 0xFFFF)
                .ok_or_else(|| ApiError::argument(format!("input {n}: a whole number, 0 to 65534")))?,
        ),
        _ => {
            return Err(ApiError::argument(
                "input: a gamepad's code (slots 0 and 1), a key's name (2 and 3), 0 or 1 (4), or null",
            ));
        }
    };
    Ok((slot, code))
}

/// A key's name as a text: its own (`"F7"`), `Key %d` for one with none, `None` for no key.
fn key_text(vk: i32) -> J {
    if vk <= 0 {
        return json!({ "key": "None", "vars": [] });
    }
    hb::key_name(vk).map_or_else(|| json!({ "key": "Key %d", "vars": [vk] }), |n| json!({ "key": n, "vars": [] }))
}

/// A binding's state as the mod reads it, from the host's inputs (`host_sys::bindings`) and its setting's row (its
/// Toggle's value and default; none: off, Sprint's on), with the gamepad's inputs it takes, named on `face`'s controller.
fn binding_json(r: Option<&MenuRow>, button: i32, face: i32) -> J {
    let (pad, toggle) = (hb::has_pad(button), hb::has_toggle(button));
    let lit = |t: &str| json!({ "key": t, "vars": [] });
    let pads = pad.then(|| [0, 1].map(|slot| lit(hb::pad_name(hb::binding(hb::Set::Pad, button, slot), face))));
    let keys = [0, 1].map(|slot| key_text(hb::binding(hb::Set::Key, button, slot)));
    let on = r.map_or(button == hb::SPRINT, |r| r.value == SettingValue::Bool(true));
    let default = r.map_or(button == hb::SPRINT, |r| r.default == SettingValue::Bool(true));
    let inputs: Vec<J> = if pad {
        (0..hb::PAD_N).map(|c| json!({ "code": c, "name": lit(hb::pad_name(c, face)) })).collect()
    } else {
        Vec::new()
    };
    json!({ "pad": pads, "keys": keys, "toggle": toggle.then(|| lit(if on { "On" } else { "Off" })),
        "isDefault": hb::is_default(button) && (!toggle || on == default), "inputs": inputs })
}

/// A binding's row's text: its inputs' names (its gamepad's two, then its keys), tab-separated, each a text key of
/// its own (the menu mod looks each up), so the row's state moves on when the host's inputs do and its line is drawn
/// again.
fn binding_text(button: i32, face: i32) -> String {
    let pads =
        hb::has_pad(button).then(|| [0, 1].map(|slot| hb::pad_name(hb::binding(hb::Set::Pad, button, slot), face)));
    let keys = [0, 1].map(|slot| match hb::binding(hb::Set::Key, button, slot) {
        vk if vk <= 0 => "None".to_owned(),
        vk => hb::key_name(vk).unwrap_or_else(|| format!("Key {vk}")),
    });
    pads.into_iter().flatten().map(str::to_owned).chain(keys).collect::<Vec<_>>().join("\t")
}

/// A binding's question before `code` goes to its slot (`"F7 is used by Jump."`: the input, then the controls that use
/// it, each its name: [`hb::LABELS`]), `""` when no other control uses it.
fn binding_question(button: i32, slot: u16, code: Option<u16>, face: i32) -> J {
    let none = json!({ "key": "", "vars": [] });
    let Some(code) = code.map(i32::from) else { return none };
    let set = if bind::PAD.contains(&slot) {
        hb::Set::Pad
    } else if bind::KEY.contains(&slot) {
        hb::Set::Key
    } else {
        return none;
    };
    let conflicts = hb::conflicts(set, button, i32::from(slot & 1), code);
    let mut names: Option<J> = None;
    for b in (0..64).filter(|b| conflicts >> b & 1 != 0) {
        let Some(name) = usize::try_from(b).ok().and_then(|i| hb::LABELS.get(i)) else { continue };
        let one = json!({ "key": name, "vars": [] });
        names = Some(match names {
            None => json!({ "key": "%s", "vars": [one] }),
            Some(before) => json!({ "key": "%s, %s", "vars": [before, one] }),
        });
    }
    let Some(names) = names else { return none };
    let input = match set {
        hb::Set::Pad => json!({ "key": hb::pad_name(code, face), "vars": [] }),
        hb::Set::Key => key_text(code),
    };
    json!({ "key": "%s is used by %s.", "vars": [input, names] })
}

/// A settings service's row's state as the mod reads it: its value as the options file holds it (a choice's `first`
/// plus its index), shown as its `shownIf` and its capability (`needs`) say, its value's text, a choice's hint (and
/// "Takes effect after a restart" when `pending` says so), and why it is locked: its mod's reason, else this PC's.
fn service_state_json(r: &MenuRow, caps: Option<&LsCapabilities>, pending: bool) -> J {
    let index = int_of_value(&r.value);
    let choice = matches!(r.kind, SettingKind::Choice { .. });
    let value = if choice { index.saturating_add(r.native.first) } else { index };
    let mut hint = match &r.kind {
        SettingKind::Choice { hints, .. } => {
            text_json(usize::try_from(index).ok().and_then(|i| hints.get(i)).copied().unwrap_or(""))
        }
        _ => text_json(""),
    };
    // (an upscaler's choice this PC does not run: why, as the renderer says it)
    if let (Some(c), Some(need)) = (caps, usize::try_from(index).ok().and_then(|i| r.native.choice_needs.get(i))) {
        let vendor = match need.as_str() {
            "dlss" | "dlaa" => Some(0),
            "fsr3" | "fsr4" | "fsr4Aa" => Some(1),
            "xess" | "xessAa" => Some(2),
            _ => None,
        };
        if !need.is_empty()
            && !c.has(need)
            && let Some(why) = vendor.map(|v| c.upscaler_why()[v].clone()).filter(|w| !w.is_empty())
        {
            hint = text_json(&why);
        }
    }
    if pending {
        hint = if hint["key"] == "" {
            text_json("Takes effect after a restart")
        } else {
            json!({ "key": "%s\n\n%s", "vars": [hint, text_json("Takes effect after a restart")] })
        };
    }
    let text = if choice {
        usize::try_from(index)
            .ok()
            .and_then(|i| choices_of(r, caps).get(i).cloned())
            .unwrap_or_else(|| text_json(&r.text))
    } else {
        text_json(&r.text)
    };
    let shown = r.shown && r.native.needs.as_deref().is_none_or(|n| caps.is_some_and(|c| c.has(n)));
    let locked = if r.locked.is_empty() {
        caps.and_then(|c| c.locked().into_iter().find(|(k, _)| *k == r.key)).map_or(String::new(), |(_, why)| why)
    } else {
        r.locked.clone()
    };
    json!({ "value": value, "shown": shown, "fixed": false, "text": text, "hint": hint, "locked": text_json(&locked) })
}

/// A settings service's row's value for the renderer's number `v` (a choice's `first` plus its index), `None` for one
/// it does not take.
fn service_value(r: &MenuRow, v: i64) -> Option<SettingValue> {
    Some(match &r.kind {
        SettingKind::Toggle | SettingKind::Binding { .. } => SettingValue::Bool(v != 0),
        SettingKind::Choice { .. } => {
            let i = v.checked_sub(r.native.first)?;
            let n = choices_of(r, link::capabilities().as_ref()).len();
            (0..i64::try_from(n).ok()?).contains(&i).then_some(SettingValue::Int(i))?
        }
        SettingKind::Slider { .. } => SettingValue::Int(v),
        #[allow(clippy::cast_precision_loss, reason = "a whole number the menu set, far within f64's")]
        SettingKind::Number { .. } => SettingValue::Number(v as f64),
        SettingKind::Button => SettingValue::None,
        _ => return None,
    })
}

/// The text of a settings service's row's value `v` (as the options file holds it), as its row shows it.
fn service_text(r: &MenuRow, v: i64, caps: Option<&LsCapabilities>) -> J {
    match &r.kind {
        SettingKind::Toggle | SettingKind::Binding { .. } => text_json(if v != 0 { "On" } else { "Off" }),
        SettingKind::Choice { .. } => usize::try_from(v.saturating_sub(r.native.first))
            .ok()
            .and_then(|i| choices_of(r, caps).get(i).cloned())
            .unwrap_or_else(|| text_json("")),
        SettingKind::Slider { .. } if r.key == "pad_speaker_sync" => lines::sync_text(v),
        SettingKind::Slider { .. } if r.key == "dlss5_skin" => lines::dlss5_skin_text(v),
        #[allow(clippy::cast_precision_loss, reason = "a whole number the menu set, far within f64's")]
        SettingKind::Slider { .. } | SettingKind::Number { .. } => {
            text_json(&r.format.value_text(v as f64, SettingValue::Int(v) == r.default))
        }
        _ => text_json(""),
    }
}

/// An output size's `WxH` for `output_res`'s value `v` (the game's own: none).
fn size_of_value(r: &MenuRow, v: i64) -> Option<(u32, u32)> {
    let own = match &r.kind {
        SettingKind::Choice { choices, .. } => i64::try_from(choices.len()).ok()?,
        _ => return None,
    };
    let i = usize::try_from(v.checked_sub(r.native.first)?.checked_sub(own)?).ok()?;
    let caps = link::capabilities()?;
    let z = caps.sizes().get(i)?;
    Some((u32::from(z.w), u32::from(z.h)))
}

/// The renderer's status as the mod reads it (`status`): its question waiting, the Output resolution preview's seconds
/// left, the microphone test, the upscaler running, whether the menu is open.
#[must_use]
pub fn status_json(s: Option<&host_sys::settings_link::LsRendererStatus>) -> J {
    let question = match s.map_or(0, |s| s.question) {
        1 => "restart",
        2 => "keep",
        _ => "",
    };
    json!({
        "question": question,
        "previewSeconds": s.map_or(0, |s| s.preview_seconds.max(0)),
        "mic": {
            "state": s.map_or(0, |s| s.mic_state),
            "levels": s.map_or([0, 0], |s| [s.mic_levels[0].clamp(0, 1000), s.mic_levels[1].clamp(0, 1000)]),
        },
        "upscaler": s.and_then(|s| upscaler_id(s.upscaler)),
        "menuOpen": host_sys::settings_link::menu_open(),
    })
}

/// The vendor's upscaler running, by the status's number (`HOS_UPSCALER_*`: 1 DLSS, 2 FSR, 3 XeSS), as
/// `SettingsHostUpscaler` names it.
fn upscaler_id(n: u8) -> Option<&'static str> {
    match n {
        1 => Some("dlss"),
        2 => Some("fsr"),
        3 => Some("xess"),
        _ => None,
    }
}

impl Services {
    /// The settings service's rows now.
    fn menu_rows(&self) -> Arc<Vec<MenuRow>> {
        self.settings.borrow().menu().rows()
    }

    /// The controller the gamepad's inputs are named on: the Button prompts setting's, Auto the host's face.
    fn prompt_face(&self) -> i32 {
        // (Button prompts applies at the next start: the face this run shows is the start's choice)
        let at_start = self.hosts().at_start.and_then(|a| a.int_at_start("button_prompts"));
        let prompts = at_start.unwrap_or_else(|| {
            self.service_row("button_prompts").map_or(0, |r| match r.value {
                SettingValue::Int(i) => i,
                _ => 0,
            })
        });
        hb::prompt_face(prompts)
    }

    /// The settings a restart applies (`status().restart`): the keys of the placed native settings that take a restart
    /// and hold another value than at the start, in the menu's order, then `"mods"` when the mods changed.
    fn restart_pending(&self) -> Vec<String> {
        let Some(at) = self.hosts().at_start else { return Vec::new() };
        let rows = self.menu_rows();
        let keys: Vec<&str> = rows
            .iter()
            // (every placed setting that takes a restart, a mod's too (Skip title screen), as the renderer's question
            // asked for each of its rows that did)
            .filter(|r| r.restart && placed(r))
            .map(|r| r.key.as_str())
            .collect();
        let mut out = at.changed_since_start(&keys);
        // (a kept preview's size runs now: not one a restart applies)
        if let Some((started, now)) = at.output_sizes()
            && self.settings_host.borrow().flow.running(started) == now
        {
            out.retain(|k| k != "output_res");
        }
        if at.mods_changed() {
            out.push("mods".to_owned());
        }
        out
    }

    /// A change of the Output resolution to `text`'s size, asked as the live preview when it takes one: true when the
    /// renderer took it (nothing set until the player keeps it).
    fn preview_asked(&self, target: Target, text: &str) -> bool {
        let Some(size) = super::menu_flow::size_of(text) else { return false };
        let Some(at) = self.hosts().at_start else { return false };
        let Some((started, _)) = at.output_sizes() else { return false };
        let mut sv = self.settings_host.borrow_mut();
        if !sv.flow.wants_preview(size, started, at.preview_held(), false) {
            return false;
        }
        if link::preview(link::Preview::Request(size.0, size.1)) != 1 {
            return false;
        }
        sv.flow.start(target, size);
        true
    }

    /// What a question's answer or the preview's end does.
    fn menu_effect(&self, e: Effect) {
        let set = |t: &Target| match t {
            Target::Row(v) => self.set_service("output_res", i64::from(*v)),
            Target::Field(text) => self.put_service("custom_output_size", text),
        };
        match e {
            Effect::Revert => {
                let _ = link::preview(link::Preview::Revert);
            }
            Effect::Keep(t, size) => {
                if link::preview(link::Preview::Keep) == 1 && set(&t) {
                    self.settings_host.borrow_mut().flow.kept(size);
                } else {
                    host_sys::log::info("menu: the output resolution's preview could not be kept; the size before it");
                    let _ = link::preview(link::Preview::Revert);
                }
            }
            Effect::Fallback(t) => {
                // (refused before it showed: the change waits for a restart, as any other size)
                let _ = link::preview(link::Preview::Revert);
                let _ = set(&t);
            }
            Effect::Restart => {
                host_sys::log::info(&format!("menu: restart now, to apply {}", self.restart_pending().join(", ")));
                let at = self.hosts().at_start;
                restart_now(&|| at.as_ref().map_or((), |a| a.save_now()), &|a| {
                    let _ = link::action(a);
                });
            }
            Effect::Later => {
                self.settings_host.borrow_mut().flow.held = false;
                let _ = link::action(link::Action::HoldClose(false));
                let _ = link::action(link::Action::Close);
            }
        }
    }

    /// A frame of the menu's questions: the preview polled, the menu's close held while closing it asks to restart.
    fn menu_flow_step(&self) {
        let previewing = self.settings_host.borrow().flow.previewing();
        if previewing {
            let seconds = link::preview(link::Preview::Seconds);
            let effect = self.settings_host.borrow_mut().flow.poll(seconds, link::menu_open());
            if let Some(e) = effect {
                self.menu_effect(e);
            }
        }
        let pending = self.restart_pending();
        if let Some(at) = self.hosts().at_start {
            let count = at.auto_count();
            self.settings_host.borrow_mut().flow.auto_set(count, &pending, link::menu_open());
        }
        let want = self.settings_host.borrow().flow.should_ask(&pending);
        let mut sv = self.settings_host.borrow_mut();
        if want != sv.flow.held && link::action(link::Action::HoldClose(want)) == 1 {
            sv.flow.held = want;
        }
    }

    /// Dynamic resolution's run value kept as the options file shows it (the Render resolution's `shownIf` reads it):
    /// set when it is not, after the Render resolution or the Upscaler changed.
    fn dynamic_resolution_follow(&self) {
        let Some(on) = self.hosts().at_start.and_then(|a| a.dynamic_resolution()) else { return };
        let Some(row) = self.service_row(DYNAMIC_RESOLUTION) else { return };
        if row.value != SettingValue::Bool(on) {
            self.settings.borrow().menu().set(&row.mod_id, &row.key, SettingValue::Bool(on));
        }
    }

    /// What the game makes of a row's state beyond its setting's: Dynamic resolution's value (a view of the Render
    /// resolution), Test vibration's cell and line (the renderer's vibration status), Save my pipeline list's cell, and the rows'
    /// lines worded from the renderer's state (`renderer_lines`).
    fn game_state(&self, key: &str, j: &mut J, status: Option<&link::LsRendererStatus>) {
        if let Some(button) = hb::button_of(key).filter(|_| self.is_binding(key)) {
            j["text"] = text_json(&binding_text(button, self.prompt_face()));
            return;
        }
        let value = int_of(&j["value"]).map_or(0, i64::from);
        if key.starts_with("dlss5") {
            self.dlss5_state(key, value, j);
        }
        match key {
            DYNAMIC_RESOLUTION => {
                if let Some(on) = self.hosts().at_start.and_then(|a| a.dynamic_resolution()) {
                    j["value"] = json!(i64::from(on));
                    j["text"] = text_json(if on { "On" } else { "Off" });
                    if let Some(h) = lines::toggle_hint(key, on) {
                        j["hint"] = h;
                    }
                }
            }
            "test_vibration" => {
                let s = status.map_or(0, |s| usize::from(s.vibration % 16));
                j["text"] = text_json(VIBRATION_CELLS.get(s).copied().unwrap_or(VIBRATION_CELLS[2]));
                j["hint"] = text_json(VIBRATION_WHY.get(s).copied().unwrap_or(""));
            }
            "hdr" => {
                if let Some(h) = status.and_then(|s| lines::hdr_hint(value, s)) {
                    j["hint"] = h;
                }
            }
            "frame_generation" => {
                if let Some(t) = status.and_then(|s| lines::framegen_text(value, s)) {
                    j["text"] = t;
                }
            }
            "frame_generation_by" => {
                let mode = self.row_value("frame_generation").unwrap_or(0);
                let by = value;
                if let Some(h) = status.and_then(|s| lines::framegen_by_hint(by, mode, s)) {
                    j["hint"] = h;
                }
            }
            "scan_tag" => {
                if let Some(h) = status.and_then(lines::nfc_scan_hint) {
                    j["hint"] = h;
                }
            }
            "weak_laptop" => {
                if let Some(t) = status.and_then(lines::laptop_text) {
                    j["text"] = t;
                }
            }
            // (the game's own network: why DLSS, FSR 4 and XeSS are not offered)
            "dlss" if self.service_row(key).is_some_and(|r| int_of_value(&r.value) == 0) => {
                if let Some(c) = link::capabilities() {
                    j["hint"] = lines::game_upscaler_hint(j["hint"].take(), &c);
                }
            }
            "dlss_pre_bloom" | "frame_pacing" | "controller_in_background" | "invert_mouse_vertical" => {
                if let Some(h) = lines::toggle_hint(key, value != 0) {
                    j["hint"] = h;
                }
            }
            "sharpness" => {
                if let Some(h) = lines::sharpness_hint(value, self.row_value("dlss").unwrap_or(0)) {
                    j["hint"] = h;
                }
            }
            "resolution" => {
                if let Some(h) = lines::resolution_hint(value, self.row_value("dlss").unwrap_or(0)) {
                    j["hint"] = h;
                }
            }
            "frame_generation_multiplier" => {
                j["hint"] = lines::multiplier_hint(value, status.is_some_and(|s| s.fg_maker == 3));
            }
            "output_device" => {
                j["hint"] = text_json(lines::OUTPUT_DEVICE_LINE);
                if status.is_some_and(|s| s.row_bits & link::ROW_OUTPUT_FORCED != 0) {
                    j["text"] = text_json("Overridden by HOS_AUDIO_DEVICE");
                } else {
                    self.missing_now(key, j);
                }
            }
            "fullscreen_monitor" => {
                self.missing_now(key, j);
            }
            "microphone" => {
                if self.missing_now(key, j) {
                    j["hint"] = text_json(lines::MIC_MISSING_LINE);
                } else if value >= 2 {
                    j["hint"] = text_json(lines::MICROPHONE_LINE);
                }
            }
            "test_microphone" => {
                let testing = status.is_some_and(|s| s.mic_state & 1 != 0);
                j["text"] = if link::capabilities().is_some_and(|c| !c.has("microphone")) {
                    text_json("Unavailable")
                } else {
                    lines::mic_test_text(self.row_value("microphone").unwrap_or(0), testing)
                };
            }
            // (a shape or a size of the list: how it compares, as the old rows said)
            "ultrawide" if value >= 2 => {
                let caps = link::capabilities();
                let shape = caps
                    .as_ref()
                    .and_then(|c| usize::try_from(value - 2).ok().and_then(|i| c.aspects().get(i).cloned()));
                if let Some(h) = shape.and_then(|(shape, own)| lines::aspect_hint(&shape, own)) {
                    j["hint"] = h;
                }
            }
            "output_res" if value >= 1 => {
                if let Some(c) = link::capabilities() {
                    let sizes = c.sizes();
                    let native = sizes.iter().find(|z| z.native != 0);
                    if let Some(h) = usize::try_from(value - 1)
                        .ok()
                        .and_then(|i| sizes.get(i))
                        .and_then(|z| lines::output_size_hint(z, native))
                    {
                        j["hint"] = h;
                    }
                }
            }
            "motion_controls" => {
                if let Some(t) = lines::gyro_text(value != 0, host_sys::input::gyro_status()) {
                    j["text"] = t;
                }
            }
            "upscaling" if status.is_some_and(|s| s.row_bits & link::ROW_FILTER_UNNEEDED != 0) => {
                j["text"] = text_json("Not needed (window = output)");
            }
            "dlss_model" => {
                let (preset, small) =
                    status.map_or((0, false), |s| (s.dlss_env_preset, s.row_bits & link::ROW_DLSS_SMALL_VRAM != 0));
                if let Some(t) = lines::dlss_model_text(value, preset, small) {
                    j["text"] = t;
                }
                if preset == 0 && small && value == 0 {
                    j["hint"] = text_json(lines::DLSS_CNN_LINE);
                }
            }
            "pad_speaker_sync" => j["text"] = lines::sync_text(value),
            "threaded_rendering" => {
                if let Some(h) = lines::threaded_env_hint(|k| std::env::var_os(k).is_some()) {
                    j["hint"] = h;
                }
            }
            "save_pipeline_list" => {
                let said = match status.map_or(0, |s| s.pipeline_list) {
                    2 => "Saved",
                    3 => "Not saved",
                    _ => "Save",
                };
                j["text"] = text_json(said);
            }
            _ => {}
        }
    }

    /// DLSS 5's rows beyond their settings' (main's gpu/vk/menu/dlss5.cpp): none shows behind an Upscaler it does not run
    /// behind; the preset row says Default or Custom from the rows it sets and waits (locked) while there is no Custom
    /// set; the four strengths wait for Model strengths at Applied; Skin structure's value in words.
    fn dlss5_state(&self, key: &str, value: i64, j: &mut J) {
        use crate::settings::dlss5;
        if !lines::dlss5_upscaler(self.row_value("dlss").unwrap_or(0)) {
            j["shown"] = json!(false);
        }
        match key {
            dlss5::PRESET => {
                let rows = dlss5::values(|k| self.row_value(k));
                // (the Custom set's line: the graphics mod's, placed nowhere)
                let rows_now = self.menu_rows();
                let custom = rows_now
                    .iter()
                    .find(|r| r.key == dlss5::CUSTOM && r.mod_id == "system/graphics")
                    .and_then(|r| match &r.value {
                        SettingValue::Text(t) => Some(t.as_str()),
                        _ => None,
                    })
                    .unwrap_or("");
                let preset = dlss5::preset_of(&rows);
                j["value"] = json!(preset);
                j["text"] = text_json(if preset == 0 { "Default" } else { "Custom" });
                if let Some(why) = dlss5::no_custom(&rows, custom) {
                    j["locked"] = text_json(why);
                }
            }
            k if dlss5::STRENGTH_ROWS.contains(&k) => {
                if self.row_value("dlss5_strengths").unwrap_or(dlss5::APPLIED) != dlss5::APPLIED {
                    j["locked"] = text_json(dlss5::STRENGTHS_LOCKED);
                }
                if k == "dlss5_skin" {
                    j["text"] = lines::dlss5_skin_text(value);
                }
            }
            _ => {}
        }
    }

    /// A device row on its chosen device while that is not connected (its last entry, [`missing_choice`]): its value
    /// and text the entry's; true when it is.
    fn missing_now(&self, key: &str, j: &mut J) -> bool {
        let Some(r) = self.service_row(key) else { return false };
        let caps = link::capabilities();
        let Some(list) = r.native.choices_from.as_deref() else { return false };
        let Some(entry) = link::status().as_ref().and_then(|s| missing_choice(list, s)) else { return false };
        let n = choices_of(&r, caps.as_ref()).len();
        j["value"] = json!(i64::try_from(n).unwrap_or(1).saturating_sub(1).saturating_add(r.native.first));
        j["text"] = entry;
        true
    }

    /// A placed row's value as the options file holds it (a choice's `first` plus its index), `None` for none.
    fn row_value(&self, key: &str) -> Option<i64> {
        self.service_row(key).map(|r| int_of_value(&r.value) + r.native.first)
    }

    /// Whether `key` is a binding (the Controls grid's).
    fn is_binding(&self, key: &str) -> bool {
        self.service_row(key).is_some_and(|r| matches!(r.kind, SettingKind::Binding { .. }))
    }

    /// The settings service's row of `key` set to `v` (as the options file holds it): true when it takes it.
    fn set_service(&self, key: &str, v: i64) -> bool {
        let Some(row) = self.service_row(key) else { return false };
        let Some(value) = service_value(&row, v) else { return false };
        self.settings.borrow().menu().set(&row.mod_id, &row.key, value);
        true
    }

    /// The settings service's text row of `key` set to `text`: true when it is one.
    fn put_service(&self, key: &str, text: &str) -> bool {
        let Some(row) = self.service_row(key).filter(|r| matches!(r.kind, SettingKind::Text { .. })) else {
            return false;
        };
        self.settings.borrow().menu().set(&row.mod_id, &row.key, SettingValue::Text(text.to_owned()));
        true
    }

    /// The settings service's placed row of `key`.
    fn service_row(&self, key: &str) -> Option<MenuRow> {
        self.menu_rows().iter().find(|r| r.key == key && placed(r)).cloned()
    }

    /// `settingsHost.changed`, when the generation moved on or the menu opened or closed (the acquire phase, after
    /// the game's moments). Nothing is read while no mod holds `settings.host`.
    pub(crate) fn settings_host_step(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        if !self.held_by_any("settings.host") {
            return;
        }
        self.menu_flow_step();
        self.dynamic_resolution_follow();
        let now = (generation_of(&self.settings.borrow().menu().rows()), host_sys::settings_link::menu_open());
        let sv = self.settings_host.get_mut();
        let told = &mut sv.told;
        if *told == Some(now) {
            return;
        }
        *told = Some(now);
        let payload = SettingsHostChanged { generation: i64::try_from(now.0).unwrap_or(i64::MAX), menu_open: now.1 };
        if let Some(n) = super::event_number("settingsHost.changed") {
            scripts.fire(main, self, n, &payload.to_value(), None);
        }
    }
}

impl SettingsHostApi for Services {
    fn state(&self, _cx: &mut CallCx<'_>) -> ApiResult<Json> {
        let why: Option<&str> = None;
        let ops: &[&str] = {
            &[
                "decls",
                "rows",
                "texts",
                "set",
                "press",
                "putText",
                "binding",
                "bindQuestion",
                "bind",
                "status",
                "answer",
            ]
        };
        Json::from_value(&json!({
            "channel": why.is_none(), "why": why, "ops": ops, "generation": generation_of(&self.menu_rows()),
            "menuOpen": host_sys::settings_link::menu_open(),
            "upscaler": link::status().and_then(|s| upscaler_id(s.upscaler)),
        }))
    }

    fn decls(&self, _cx: &mut CallCx<'_>, keys: &Json, pages: &Json, since: i64) -> ApiResult<Json> {
        let keys = strings_of(keys, "keys")?;
        let pages = strings_of(pages, "pages")?;
        let rows = self.menu_rows();
        let generation = generation_of(&rows);
        // (the caller's generation still the one: nothing read, nothing made)
        if u64::try_from(since).is_ok_and(|s| s == generation) {
            return Json::tree(json!({ "generation": generation, "decls": J::Null }));
        }
        read_count(0, 1);
        Json::tree(json!({ "generation": generation, "decls": read_decls(&rows, &keys, &pages) }))
    }

    fn rows(&self, _cx: &mut CallCx<'_>, keys: &Json) -> ApiResult<Json> {
        let keys = list_of(keys, "keys")?;
        let keys = keys
            .iter()
            .map(|k| k.as_str().ok_or_else(|| ApiError::argument("keys: each a row's key, a string")))
            .collect::<ApiResult<Vec<&str>>>()?;
        read_count(1, keys.len());
        let rows = self.menu_rows();
        tell_page(&mut self.settings_host.borrow_mut().page_told, &rows, &keys, &|a| {
            let _ = link::action(a);
        });
        let caps = link::capabilities();
        let status = link::status();
        let pending = self.restart_pending();
        let out = keys
            .iter()
            .map(|k| {
                if super::recordings::owns(k) {
                    return self.settings_host.borrow_mut().recordings.state(k).unwrap_or(J::Null);
                }
                let Some(r) = rows.iter().find(|r| r.key == *k && placed(r)) else { return J::Null };
                let mut j = service_state_json(r, caps.as_ref(), pending.iter().any(|p| p == k));
                self.game_state(k, &mut j, status.as_ref());
                j
            })
            .collect();
        Json::from_value(&J::Array(out))
    }

    fn texts(&self, _cx: &mut CallCx<'_>, key: &str, values: &Json) -> ApiResult<Json> {
        let values = list_of(values, "values")?;
        read_count(2, values.len());
        let mut out = Vec::with_capacity(values.len());
        for v in &values {
            let v = int_of(v).ok_or_else(|| ApiError::argument("values: each a whole number"))?;
            let caps = link::capabilities();
            out.push(
                self.service_row(key).map_or_else(|| text_json(""), |r| service_text(&r, i64::from(v), caps.as_ref())),
            );
        }
        Json::from_value(&J::Array(out))
    }

    fn set(&self, _cx: &mut CallCx<'_>, key: &str, value: i64, promise: Promise) -> ApiResult<()> {
        let Ok(v) = i32::try_from(value) else {
            promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value."));
            return Ok(());
        };
        // (a binding's slot is bind's, never a set's: its bits would name a slot. Only a binding's: another row's
        // value may be negative, as the Frame rate cap's -1)
        if !set_takes(self.is_binding(key), v) {
            return Err(ApiError::argument(format!("value {value}: a binding's inputs are bound with bind()")));
        }
        // (a value shown only, or past the row's top here: no step of it reaches it)
        if self.service_row(key).is_some_and(|r| !pickable(&r, i64::from(v))) {
            promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value."));
            return Ok(());
        }
        // (a game row its mod locked takes no change, also through the renderer's mirror of it)
        if let Some(row) = self.service_row(key).filter(|r| !r.locked.is_empty()) {
            promise.reject(locked(&row));
            return Ok(());
        }
        if key == "output_res"
            && let Some((w, h)) = self.service_row(key).and_then(|r| size_of_value(&r, i64::from(v)))
            && self.preview_asked(Target::Row(v), &format!("{w}x{h}"))
        {
            promise.resolve(Value::Bool(true));
            return Ok(());
        }
        if key == DYNAMIC_RESOLUTION
            && let Some(at) = self.hosts().at_start
            && at.set_dynamic_resolution(v != 0)
        {
            // (a change of a scaling row of the preset's: the Quality preset is Custom from now on)
            let _ = self.set_service("quality_preset", 0);
            self.dynamic_resolution_follow();
            promise.resolve(Value::Bool(true));
        } else if self.set_service(key, i64::from(v)) {
            promise.resolve(Value::Bool(true));
        } else if self.service_row(key).is_some() {
            promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value."));
        } else {
            promise.reject(ApiError::settings_host("unknown_row", format!("The menu has no row \"{key}\".")));
        }
        Ok(())
    }

    fn press(&self, _cx: &mut CallCx<'_>, key: &str, promise: Promise) -> ApiResult<()> {
        let lock = self.service_row(key).filter(|r| !r.locked.is_empty());
        if let Some(row) = lock {
            promise.reject(locked(&row));
        } else if super::recordings::owns(key) {
            let drift = self.service_row("drift_correction").map_or(1, |r| match r.value {
                SettingValue::Int(i) => i,
                _ => 1,
            });
            self.settings_host.borrow_mut().recordings.press(key, super::recordings::sync_of(drift));
            promise.resolve(Value::Bool(true));
        } else if link::action(link::Action::Press(key)) == 1 {
            // (the renderer's buttons: its MENU_PRESS table)
            promise.resolve(Value::Bool(true));
        } else if let Some(row) = self.service_row(key).filter(|r| r.kind == SettingKind::Button) {
            self.settings.borrow().menu().set(&row.mod_id, &row.key, SettingValue::None);
            promise.resolve(Value::Bool(true));
        } else {
            promise.reject(ApiError::settings_host("unknown_row", format!("The menu took no press of \"{key}\".")));
        }
        Ok(())
    }

    fn put_text(&self, _cx: &mut CallCx<'_>, key: &str, text: &str, promise: Promise) -> ApiResult<()> {
        if text.len() > TEXT_MAX {
            return Err(ApiError::argument(format!("text: {} bytes, at most {TEXT_MAX}", text.len())));
        }
        if key == "custom_output_size"
            && let Err(why) = crate::settings::output_text_line(text)
        {
            // (a size the field does not take: why, as its line said it)
            promise.reject(ApiError::settings_host("off_step", why));
        } else if (key == "custom_output_size" && self.preview_asked(Target::Field(text.to_owned()), text))
            || self.put_service(key, text)
        {
            promise.resolve(Value::Bool(true));
        } else {
            promise.reject(ApiError::settings_host("unknown_row", format!("The menu took no text of \"{key}\".")));
        }
        Ok(())
    }

    fn status(&self, _cx: &mut CallCx<'_>) -> ApiResult<Json> {
        let st = host_sys::settings_link::status();
        let mut j = status_json(st.as_ref());
        // (the questions are the game's: the preview's countdown, the restart once the player closed the menu)
        let pending = self.restart_pending();
        let close_asked = st.as_ref().is_some_and(|s| s.close_asked != 0);
        let (question, seconds) = self.settings_host.borrow().flow.question(close_asked, &pending);
        j["question"] = json!(question);
        j["previewSeconds"] = json!(seconds);
        j["restart"] = json!(if question == "restart" { pending } else { Vec::new() });
        Json::from_value(&j)
    }

    fn answer(&self, _cx: &mut CallCx<'_>, yes: bool, promise: Promise) -> ApiResult<()> {
        let pending = self.restart_pending();
        let close_asked = host_sys::settings_link::status().is_some_and(|s| s.close_asked != 0);
        let effect = self.settings_host.borrow_mut().flow.answer(yes, close_asked, &pending);
        let taken = effect.is_some();
        if let Some(e) = effect {
            self.menu_effect(e);
        }
        promise.resolve(Value::Bool(taken));
        Ok(())
    }

    fn binding(&self, _cx: &mut CallCx<'_>, key: &str) -> ApiResult<Json> {
        let Some(button) = hb::button_of(key) else { return Ok(Json::null()) };
        Json::from_value(&binding_json(self.service_row(key).as_ref(), button, self.prompt_face()))
    }

    fn bind_question(&self, _cx: &mut CallCx<'_>, key: &str, slot: i64, input: &Json) -> ApiResult<Json> {
        let (slot, code) = input_code(slot, input)?;
        let Some(button) = hb::button_of(key) else { return Json::from_value(&json!({ "key": "", "vars": [] })) };
        Json::from_value(&binding_question(button, slot, code, self.prompt_face()))
    }

    fn bind(
        &self,
        _cx: &mut CallCx<'_>,
        key: &str,
        slot: i64,
        input: &Json,
        swap: bool,
        promise: Promise,
    ) -> ApiResult<()> {
        let (slot, code) = input_code(slot, input)?;
        if slot == bind::TOGGLE {
            // (a control's Toggle is its bind_* setting)
            if self.set_service(key, i64::from(code.unwrap_or(0) != 0)) {
                promise.resolve(Value::Bool(true));
            } else {
                promise.reject(ApiError::settings_host("unknown_row", format!("The menu has no row \"{key}\".")));
            }
            return Ok(());
        }
        let Some(button) = hb::button_of(key) else {
            promise.reject(ApiError::settings_host("unknown_row", format!("The menu has no row \"{key}\".")));
            return Ok(());
        };
        let (set, at) = if bind::PAD.contains(&slot) { (hb::Set::Pad, slot) } else { (hb::Set::Key, slot - 2) };
        if set == hb::Set::Pad && !hb::has_pad(button) {
            promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value."));
            return Ok(());
        }
        match hb::bind(set, button, i32::from(at), code.map(i32::from), swap) {
            hb::Bound::Done => {
                // (the controls' lines and the Layout preset written as the host now holds them)
                if let Some(a) = self.hosts().at_start {
                    a.controls_changed();
                }
                promise.resolve(Value::Bool(true));
            }
            hb::Bound::Taken => settle_set(-3, key, promise),
            hb::Bound::Refused => settle_set(-2, key, promise),
        }
        Ok(())
    }
}

/// Whether a `set` of `v` is one (a binding's input is `bind`'s alone, its slot bits never a set's value).
fn set_takes(binding: bool, v: i32) -> bool {
    !(binding && v & (bind::ASK | bind::SWAP) != 0)
}

/// The page the menu shows told to the renderer (`Action::Page`) when it moved: the page of the first placed row among
/// the keys `rows` read (the menu reads a page's rows as it shows it; a key of no row, the Play recording page's, says
/// nothing). The renderer runs the microphone test while it is Audio (menu_on_tab).
fn tell_page(told: &mut Option<String>, rows: &[MenuRow], keys: &[&str], act: &dyn Fn(link::Action<'_>)) {
    let page = keys.iter().find_map(|k| rows.iter().find(|r| r.key == *k && placed(r) && !r.section.tab.is_empty()));
    let Some(page) = page.map(|r| r.section.tab.as_ref()) else { return };
    if told.as_deref() != Some(page) {
        act(link::Action::Page(page));
        *told = Some(page.to_owned());
    }
}

/// Restart now, in the old order: nothing lost. The options file written and the pipeline cache saved whole, then the
/// renderer's Restart pressed (the window closes, the game starts again).
fn restart_now(save_options: &dyn Fn(), act: &dyn Fn(link::Action<'_>)) {
    save_options();
    act(link::Action::SaveCache);
    act(link::Action::Press("restart"));
}

#[cfg(test)]
mod tests {
    #[test]
    fn restart_now_saves_before_it_restarts() {
        use std::cell::RefCell;
        let log = RefCell::new(Vec::new());
        restart_now(&|| log.borrow_mut().push("options".to_owned()), &|a| log.borrow_mut().push(format!("{a:?}")));
        assert_eq!(*log.borrow(), ["options", "SaveCache", "Press(\"restart\")"], "the saves first, then the restart");
    }

    #[test]
    fn the_rows_read_tell_the_renderer_the_page_shown() {
        use std::cell::RefCell;
        let row = |key: &str, tab: &str| MenuRow {
            mod_id: "system/audio".into(),
            key: key.into(),
            label: key.into(),
            help: String::new(),
            kind: SettingKind::Button,
            section: crate::settings::Section {
                tab: tab.to_owned().into(),
                heading: "".into(),
                order: 0,
                after: None,
                before: None,
            },
            restart: false,
            preset_exempt: true,
            value: SettingValue::None,
            text: String::new(),
            format: crate::settings::Format::PLAIN,
            default: SettingValue::None,
            shown: true,
            locked: String::new(),
            native: crate::settings::NativeUse::default(),
        };
        let rows = [row("test_microphone", "audio"), row("vsync", "graphics"), row("fov", "mods")];
        let log = RefCell::new(Vec::new());
        let act = |a: link::Action<'_>| log.borrow_mut().push(format!("{a:?}"));
        let mut told = None;
        tell_page(&mut told, &rows, &["@question", "test_microphone"], &act);
        tell_page(&mut told, &rows, &["test_microphone"], &act);
        tell_page(&mut told, &rows, &["fov", "recording_1"], &act);
        tell_page(&mut told, &rows, &["vsync"], &act);
        assert_eq!(
            *log.borrow(),
            ["Page(\"audio\")", "Page(\"graphics\")"],
            "Audio told once (the mic test runs there: menu_on_tab), nothing for keys of no placed row, then Graphics"
        );
    }

    #[test]
    fn a_negative_value_is_a_rows_and_a_slots_bits_only_a_bindings() {
        assert!(set_takes(false, -1), "the Frame rate cap's Uncapped, -1: a choice's value, not a binding's slot");
        assert!(set_takes(false, 6));
        assert!(!set_takes(true, -1), "a binding's set with the slot bits is bind's");
        assert!(!set_takes(true, bind::ASK | 3));
        assert!(set_takes(true, 3));
    }

    use super::*;

    /// `decls` leaves each field at its default out, as SettingsHostDecl says (the menu fills them, host.ts `filled`).
    #[test]
    fn a_declarations_fields_at_their_defaults_are_left_out() {
        let full = json!({
            "key": "vsync", "page": "graphics", "section": "", "kind": "toggle", "label": { "key": "VSync", "vars": [] },
            "help": { "key": "", "vars": [] }, "lo": 0, "hi": 0, "step": 1, "default": 0, "choices": [], "opens": "",
            "verb": { "key": "", "vars": [] }, "confirm": { "key": "", "vars": [] }, "unit": null, "displayScale": null,
            "mod": "system/graphics", "after": null, "before": null, "order": 0, "notPickable": [],
            "flags": { "restart": true, "presetExempt": false, "stopsAtEnds": false, "wraps": false,
                "commitOnRelease": false, "hints": false, "game": true, "live": false },
        });
        assert_eq!(
            sparse(full),
            json!({ "key": "vsync", "page": "graphics", "kind": "toggle", "label": { "key": "VSync" },
                "mod": "system/graphics", "flags": { "restart": true, "game": true } })
        );
        let kept = json!({ "key": "k", "page": "p", "kind": "slider", "label": { "key": "%d", "vars": [3] }, "lo": 5,
            "hi": 9, "step": 2, "unit": "%", "choices": [{ "key": "Off", "vars": [] }] });
        assert_eq!(
            sparse(kept),
            json!({ "key": "k", "page": "p", "kind": "slider", "label": { "key": "%d", "vars": [3] }, "lo": 5, "hi": 9,
                "step": 2, "unit": "%", "choices": [{ "key": "Off" }] })
        );
    }

    #[test]
    fn a_binding_input_is_its_slots_code() {
        let j = |t: &str| Json::parse(t).expect("json");
        assert_eq!(input_code(0, &j("5")).expect("pad"), (0, Some(5)));
        assert_eq!(input_code(2, &j("null")).expect("clear"), (2, None));
        assert_eq!(input_code(4, &j("true")).expect("toggle"), (4, Some(1)));
        assert!(input_code(2, &j("5")).is_err(), "a key by its name");
        assert!(input_code(0, &j("\"F7\"")).is_err(), "a pad's input by its code");
        assert!(input_code(5, &j("1")).is_err(), "no slot 5");
        assert!(input_code(0, &j("65535")).is_err(), "the clear code is null's");
    }

    /// A choice of the graphics area's, as the settings service gives its row.
    fn choice(key: &str, own: &[&'static str], list: Option<&str>, value: i64) -> MenuRow {
        MenuRow {
            mod_id: "system/graphics".into(),
            key: key.into(),
            label: key.into(),
            help: String::new(),
            kind: SettingKind::Choice { choices: own.to_vec().into(), hints: Vec::new().into() },
            section: crate::settings::Section {
                tab: "graphics".into(),
                heading: "".into(),
                order: 0,
                after: None,
                before: None,
            },
            restart: true,
            preset_exempt: true,
            value: SettingValue::Int(value),
            text: String::new(),
            format: crate::settings::Format::PLAIN,
            default: SettingValue::Int(0),
            shown: true,
            locked: String::new(),
            native: crate::settings::NativeUse { choices_from: list.map(str::to_owned), ..Default::default() },
        }
    }

    #[test]
    fn a_choices_list_and_its_texts_are_this_pcs() {
        let mut caps = LsCapabilities { n_sizes: 2, n_locked: 1, ..LsCapabilities::default() };
        caps.sizes[0] = host_sys::settings_link::LsSize {
            w: 2560,
            h: 1440,
            picture_w: 3440,
            picture_h: 1440,
            ..Default::default()
        };
        caps.sizes[1] = host_sys::settings_link::LsSize { w: 3840, h: 2160, native: 1, ..Default::default() };
        caps.locked[0].key[..10].copy_from_slice(b"output_res");
        caps.locked[0].why[..4].copy_from_slice(b"Busy");
        let r = choice("output_res", &["Game's (2048x1152)"], Some("outputSizes"), 2);
        let d = service_decl_json(&r, Some(&caps));
        assert_eq!((d["lo"].clone(), d["hi"].clone()), (json!(0), json!(2)), "its own, then the PC's two");
        assert_eq!(d["choices"][1], json!({ "key": "%ux%u", "vars": [3440, 1440] }), "the picture it makes");
        assert_eq!(d["choices"][2], json!({ "key": "%ux%u (native)", "vars": [3840, 2160] }));
        let st = service_state_json(&r, Some(&caps), true);
        assert_eq!(st["text"], d["choices"][2]);
        assert_eq!(st["locked"], text_json("Busy"), "locked here, as the renderer says why");
        assert_eq!(st["hint"], text_json("Takes effect after a restart"));
        assert_eq!(service_value(&r, 3), None, "past the list");
        let none = service_decl_json(&r, None);
        assert_eq!(none["hi"], 0, "no capabilities yet: its own choice alone");
    }

    #[test]
    fn the_menus_language_moves_the_generation_on() {
        use host_sys::settings_link::{LsRendererStatus, fake_set};
        let lang = |code: &str| {
            let mut st = LsRendererStatus::default();
            st.menu_lang[..code.len()].copy_from_slice(code.as_bytes());
            fake_set(None, Some(st));
        };
        lang("en");
        let en = generation_of(&[]);
        assert_eq!(generation_of(&[]), en, "the same while nothing changed");
        lang("fr");
        let fr = generation_of(&[]);
        assert_ne!(fr, en, "another language: the menu's texts made again");
        assert!(fr < 1 << 53, "a number JavaScript holds exactly");
        lang("en");
        assert_eq!(generation_of(&[]), en, "back to English");
        fake_set(None, None);
    }

    #[test]
    fn a_custom_output_size_is_checked_as_its_field_did() {
        use crate::settings::output_text_line as line;
        assert_eq!(line(""), Ok("0x0".to_owned()), "emptied: the game's own");
        assert_eq!(line(" 3443x1441 "), Ok("3440x1440".to_owned()), "each rounded down to a multiple of 8");
        assert!(line("3440").is_err(), "no height");
        assert!(line("600x400").is_err(), "too small");
        assert!(line("1000x1000").is_err(), "squarer than 5:4");
        assert!(line("5760x1080").is_ok() && line("5768x1080").is_err(), "48:9 at most");
    }

    #[test]
    fn a_row_a_capability_hides_is_not_shown() {
        let mut r = choice("nvidia_reflex", &["Off", "On"], None, 0);
        r.native.needs = Some("reflex".into());
        assert_eq!(service_state_json(&r, None, false)["shown"], false);
        let caps = LsCapabilities { has: 1 << 12, ..LsCapabilities::default() };
        assert_eq!(service_state_json(&r, Some(&caps), false)["shown"], true, "Reflex here");
    }

    #[test]
    fn a_game_rows_scale_and_lock_reach_the_menu() {
        let r = MenuRow {
            mod_id: "system/grass".into(),
            key: "sim_turf_fade_start".into(),
            label: "Fade start".into(),
            help: String::new(),
            kind: SettingKind::Slider { lo: 0, hi: 649, step: 1 },
            section: crate::settings::Section {
                tab: "sim_turf_settings".into(),
                heading: "".into(),
                order: 20,
                after: None,
                before: None,
            },
            restart: false,
            preset_exempt: true,
            value: SettingValue::Int(64),
            text: "6.4m".into(),
            format: crate::settings::Format { unit: "m".into(), default_text: None, scale: Some(0.1) },
            default: SettingValue::Int(0),
            shown: true,
            locked: "Visit an area with simulated turf to tune it.".into(),
            native: crate::settings::NativeUse::default(),
        };
        let d = service_decl_json(&r, None);
        assert_eq!(d["displayScale"], json!(0.1));
        assert_eq!(d["unit"], "m");
        let s = service_state_json(&r, None, false);
        assert_eq!(s["locked"], json!({ "key": "Visit an area with simulated turf to tune it.", "vars": [] }));
        assert_eq!(s["value"], 64, "the value unscaled");
        assert_eq!(service_text(&r, 125, None), text_json("12.5m"), "a value's text scaled");
        let plain = MenuRow { format: crate::settings::Format::PLAIN, locked: String::new(), ..r };
        assert_eq!(service_decl_json(&plain, None)["displayScale"], J::Null);
        assert_eq!(service_state_json(&plain, None, false)["locked"], json!({ "key": "", "vars": [] }));
    }

    #[test]
    fn a_bindings_inputs_and_question_are_the_hosts() {
        use host_sys::bindings::fake;
        host_sys::fake::reset();
        let a = hb::button_of("bind_a").expect("a control");
        let b = hb::button_of("bind_b").expect("a control");
        fake::bind(hb::Set::Pad, a, 0, 1);
        fake::bind(hb::Set::Key, a, 0, 0x76);
        fake::bind(hb::Set::Key, b, 0, 0x20);
        let r = MenuRow {
            mod_id: "system/controls".into(),
            key: "bind_a".into(),
            label: "A".into(),
            help: String::new(),
            kind: SettingKind::Binding { pad: true, toggle: true },
            section: crate::settings::Section {
                tab: "controls_page".into(),
                heading: "bindings".into(),
                order: 10,
                after: None,
                before: None,
            },
            restart: false,
            preset_exempt: true,
            value: SettingValue::Bool(true),
            text: "On".into(),
            format: crate::settings::Format::PLAIN,
            default: SettingValue::Bool(false),
            shown: true,
            locked: String::new(),
            native: crate::settings::NativeUse::default(),
        };
        let j = binding_json(Some(&r), a, 0);
        assert_eq!(j["pad"][0], json!({ "key": "A", "vars": [] }), "the Switch's names");
        assert_eq!(j["pad"][1], json!({ "key": "None", "vars": [] }));
        assert_eq!(j["keys"][0], json!({ "key": "F7", "vars": [] }));
        assert_eq!(j["keys"][1], json!({ "key": "None", "vars": [] }));
        assert_eq!(j["toggle"], json!({ "key": "On", "vars": [] }));
        assert_eq!(j["isDefault"], false, "its toggle is not its default");
        assert_eq!(j["inputs"].as_array().map(Vec::len), Some(21));
        let q = binding_question(a, bind::KEY[1], Some(0x20), 0);
        assert_eq!(
            q,
            json!({ "key": "%s is used by %s.", "vars": [{ "key": "Space", "vars": [] },
            { "key": "%s", "vars": [{ "key": "B", "vars": [] }] }] })
        );
        assert_eq!(binding_question(a, bind::KEY[1], Some(0x41), 0)["key"], "", "no other control uses it");
        assert_eq!(binding_text(a, 0), "A\tNone\tF7\tNone", "the row's text: its inputs, tab-separated");
        assert_eq!(
            binding_json(None, hb::SPRINT, 0)["toggle"],
            json!({ "key": "On", "vars": [] }),
            "Sprint's, by default"
        );
    }
}
