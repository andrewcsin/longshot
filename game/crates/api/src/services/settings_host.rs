//! `longshot/settings-host`: the game's settings for the system mod that draws the Insert menu (`system/menu`,
//! TypeScript), which lays them out itself (its tabs, pages, headings and order, by key): the declarations, each row's
//! state and its values' texts, the player's changes made by key, and the renderer's status (its questions, the
//! microphone test's levels). Data only: the mod draws everything. Its permission, `settings.host`, is a system mod's
//! alone (`docs/dev/reference/settings-declarations.md`).
//!
//! #2434 step e: a declaration is the settings service's (every setting with a place: Longshot's own area mods' and
//! any mod's), with what only the renderer's row of the same key knows still taken from it (a slider's unit, the end of a
//! list the renderer fills, the confirm dialog's words); the renderer's rows the service does not declare (the
//! recordings' buttons) are given as they are. A row's state, its texts and the player's changes go to the renderer's
//! row while it has one (its effects are still its own), else to the settings service. Step f moves them to the service
//! whole and deletes the renderer's rows.
//!
//! A change settles its Promise at once with the renderer's answer; the engine hands it to the mod at the next acquire
//! phase. `changed` fires when the declarations' generation moves on or the menu opens or closes.

use std::collections::HashMap;
use std::sync::Arc;

use game_sites::MainThread;
use host_sys::bindings as hb;
use host_sys::renderer_settings::{self as rs, Decl, Kind, State, bind};
use host_sys::settings_link as link;

use super::menu_flow::{Effect, Target};
use serde_json::{Value as J, json};

use crate::settings::{AREA_MODS, MenuRow, SettingKind, SettingValue};

use crate::bindings::{SettingsHostApi, SettingsHostChanged};
use crate::call::{CallCx, Promise};
use crate::error::{ApiError, ApiResult};
use crate::script::ScriptHost;
use crate::value::{Json, ToValue, Value};

use super::Services;

/// The renderer's option that says the Insert menu is open (`MkwVkRenderer.option` 1).
pub const MENU_OPEN: i32 = 1;
/// Keys or values one call takes, at most.
pub const KEYS_MAX: usize = 4096;
/// A text row's text, at most.
pub const TEXT_MAX: usize = 4096;

/// What the service remembers between frames: what `changed` last said, and the declarations read off the script's
/// thread (`decls` never waits on the renderer: its lock and the menu's first build can take milliseconds).
#[derive(Debug, Default)]
pub(crate) struct SettingsHostService {
    told: Option<(u64, bool, u64)>,
    /// The declarations' answer as the mod reads it, by its generation: written as JSON where it was read (off the
    /// script's thread), so `decls` hands the script the text alone.
    ready: Option<(u64, Answer)>,
    /// A read under way: its answer comes through here (the fake game's: read at the next step, `fake::settings::hold`).
    building: Option<std::sync::mpsc::Receiver<(u64, Answer)>>,
    /// The settings service's rows the read under way reads (the fake game's, read at its next step).
    rows: Arc<Vec<MenuRow>>,
    /// The Play recording page's (the host's input recordings).
    recordings: super::recordings::Recordings,
    /// The menu's questions, the game's own: the Output resolution's preview and the restart asked at the close.
    flow: super::menu_flow::MenuFlow,
}

/// `decls`'s answer, written; or why it could not be.
type Answer = Result<Json, ApiError>;

/// The renderer's keys of the rows the menu mod names otherwise: the renderer made these from their labels (#2434 step f
/// deletes them with its rows).
pub const RENDERER_KEYS: [(&str, &str); 3] = [
    ("custom_output_size", "@Custom output size"),
    ("sim_turf_reset_area", "@Reset current simulated-turf area"),
    ("bindings_reset", "@Reset to defaults"),
];

/// The renderer's key of the menu mod's `key`.
#[must_use]
pub fn renderer_key(key: &str) -> &str {
    RENDERER_KEYS.iter().find(|(k, _)| *k == key).map_or(key, |(_, r)| r)
}

/// The menu mod's key of the renderer's `key`.
fn menu_key(key: &str) -> &str {
    RENDERER_KEYS.iter().find(|(_, r)| *r == key).map_or(key, |(k, _)| k)
}

/// The renderer's rows the menu mod draws itself (the Microphone level line, the empty recordings line), or lays out
/// itself (its tabs, pages, headings and links, its questions): none of them a declaration it is given.
fn menu_own(d: &Decl) -> bool {
    matches!(d.kind, Some(Kind::Tab | Kind::Page | Kind::Heading | Kind::Link | Kind::Question) | None)
        || matches!(d.key.as_str(), "microphone_level" | "no_recordings" | "play_recording")
}

/// The settings service's rows the menu shows: each with a place in the Insert menu (a mod's page of the Mods tab is
/// the Mods tab's).
fn placed(r: &MenuRow) -> bool {
    r.section.tab != "mods"
}

/// The declarations' generation: the renderer's, moved on by the settings service's declarations too (a mod that
/// started or stopped, a language), so the mod reads them again when either changes.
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
    let renderer = rs::generation();
    // (0 stays "no renderer": closed_why)
    // (a whole number JavaScript holds exactly: below 2^53)
    if renderer == 0 { 0 } else { (renderer.wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ h) & ((1 << 53) - 1) | 1 }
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

/// A service row's whole-number range, step and default as the options file and the renderer's row hold them (a
/// choice's `first` plus its index): `(lo, hi, step, default)`.
fn numbers_of(r: &MenuRow, theirs: Option<&Decl>) -> (i64, i64, i64, i64) {
    let first = r.native.first;
    let int = |v: &SettingValue| match v {
        SettingValue::Bool(b) => i64::from(*b),
        SettingValue::Int(i) => *i,
        #[allow(clippy::cast_possible_truncation, reason = "a row's number, far within i64")]
        SettingValue::Number(n) => n.round() as i64,
        _ => 0,
    };
    match &r.kind {
        SettingKind::Toggle => (0, 1, 1, int(&r.default)),
        SettingKind::Choice { choices, .. } => {
            let n = i64::try_from(choices.len()).unwrap_or(i64::MAX).saturating_sub(1).max(0);
            // (a list the renderer goes on with: its end is the renderer's)
            let hi = match theirs {
                Some(d) if r.native.choices_from.is_some() => i64::from(d.hi),
                _ => first.saturating_add(n),
            };
            (first, hi, 1, first.saturating_add(int(&r.default)))
        }
        SettingKind::Slider { lo, hi, step } => (*lo, *hi, (*step).max(1), int(&r.default)),
        #[allow(clippy::cast_possible_truncation, reason = "a row's number, far within i64")]
        SettingKind::Number { lo, hi, step } => {
            (lo.round() as i64, hi.round() as i64, (step.round() as i64).max(1), int(&r.default))
        }
        SettingKind::Binding { .. } => theirs.map_or((0, 1, 1, 0), |d| {
            (i64::from(d.lo), i64::from(d.hi), i64::from(d.step), i64::from(d.default_value))
        }),
        _ => (0, 0, 1, 0),
    }
}

/// A settings service's row as the mod reads its declaration, with what only the renderer's row of the same key knows
/// (`theirs`).
#[must_use]
pub fn service_decl_json(r: &MenuRow, theirs: Option<&Decl>) -> J {
    use rs::flag;
    let (lo, hi, step, default) = numbers_of(r, theirs);
    let hi = top_of(r).map_or(hi, |t| hi.min(t).max(lo));
    let choices: Vec<J> = match &r.kind {
        SettingKind::Choice { choices, .. } => choices.iter().map(|c| text_json(c)).collect(),
        _ => Vec::new(),
    };
    // (a slider's unit: the renderer's while it has the row, which knows a slider whose values have texts of their own)
    let unit = match (&r.kind, theirs) {
        (_, Some(d)) => d.unit.clone(),
        (SettingKind::Slider { .. } | SettingKind::Number { .. }, None) => Some(r.format.unit.to_string()),
        _ => None,
    };
    let text_of = |t: &Option<String>| text_json(t.as_deref().unwrap_or(""));
    let confirm = r.native.confirm.as_deref().unwrap_or("");
    let has = |f: i32| theirs.is_some_and(|d| d.has(f));
    json!({
        "key": r.key, "page": r.section.tab, "section": r.section.heading, "kind": kind_name_of(&r.kind),
        "label": text_json(&r.label), "help": text_json(&r.help), "lo": lo, "hi": hi, "step": step, "default": default,
        "choices": choices, "opens": "", "verb": text_of(&r.native.verb), "confirm": text_json(confirm), "unit": unit,
        // (a game row's own scale, also while the renderer mirrors the row: its texts are the game's)
        "displayScale": if theirs.is_some_and(|d| !d.has(flag::GAME)) { None } else { r.format.scale },
        "mod": r.mod_id, "after": r.section.after, "before": r.section.before, "order": r.section.order,
        "notPickable": r.native.not_pickable,
        "flags": {
            "restart": r.restart, "presetExempt": r.preset_exempt, "stopsAtEnds": r.native.stops_at_ends,
            "wraps": r.native.wraps, "commitOnRelease": r.native.commit_on_release, "hints": has(flag::HINTS),
            "game": !AREA_MODS.contains(&r.mod_id.as_str()), "live": has(flag::LIVE),
        },
    })
}

/// The top a row's values stop at on this PC (`"choiceTop"`), `None` for none.
fn top_of(r: &MenuRow) -> Option<i64> {
    let name = r.native.choice_top.as_deref()?;
    let most = link::capabilities().map_or(0, |c| i64::from(c.dlss_fg_most));
    crate::settings::decl::choice_top(name, most)
}

/// Whether a row takes `v` from a set: not one of its values shown only (`"notPickable"`), nor past its top.
fn pickable(r: &MenuRow, v: i64) -> bool {
    !r.native.not_pickable.contains(&v) && top_of(r).is_none_or(|t| v <= t)
}

/// The declarations read now, as `decls` answers them: the settings service's placed rows, then the renderer's rows it
/// does not declare.
fn read_decls(rows: &[MenuRow]) -> (u64, Answer) {
    let generation = generation_of(rows);
    let (_, decls) = rs::list();
    let theirs: HashMap<&str, &Decl> = decls.iter().map(|d| (d.key.as_str(), d)).collect();
    let mut list: Vec<J> = Vec::with_capacity(rows.len() + 32);
    let mut ours: std::collections::HashSet<&str> = std::collections::HashSet::new();
    for r in rows.iter().filter(|r| placed(r)) {
        ours.insert(renderer_key(&r.key));
        list.push(service_decl_json(r, theirs.get(renderer_key(&r.key)).copied()));
    }
    // (the Play recording page's rows: the host's recordings, never the renderer's)
    let recordings = super::recordings::keys();
    ours.extend(recordings.iter().map(String::as_str));
    list.extend(super::recordings::decls());
    for d in decls.iter().filter(|d| !menu_own(d) && !ours.contains(d.key.as_str())) {
        let mut j = decl_json(d);
        j["key"] = J::from(menu_key(&d.key));
        list.push(j);
    }
    (generation, Json::from_value(&json!({ "generation": generation, "decls": list, "ready": true })))
}

impl SettingsHostService {
    /// A read of the declarations started, unless one is under way.
    fn start(&mut self, rows: Arc<Vec<MenuRow>>) {
        if self.building.is_some() {
            return;
        }
        self.rows = Arc::clone(&rows);
        let (tx, rx) = std::sync::mpsc::channel();
        if rs::READ_OFF_THREAD {
            let spawned = std::thread::Builder::new().name("settings-host decls".into()).spawn(move || {
                let _ = tx.send(read_decls(&rows));
            });
            if spawned.is_err() {
                return;
            }
        } else {
            drop(tx); // (read at the next step, on this thread: take)
        }
        self.building = Some(rx);
    }

    /// A read finished taken in: true when it was.
    fn take(&mut self) -> bool {
        let Some(rx) = &self.building else { return false };
        if !rs::READ_OFF_THREAD {
            if rs::held() {
                return false;
            }
            self.ready = Some(read_decls(&self.rows));
            self.building = None;
            return true;
        }
        match rx.try_recv() {
            Ok(r) => {
                self.ready = Some(r);
                self.building = None;
                true
            }
            Err(std::sync::mpsc::TryRecvError::Empty) => false,
            Err(std::sync::mpsc::TryRecvError::Disconnected) => {
                self.building = None; // (the thread ended without an answer: the next decls starts another)
                false
            }
        }
    }
}

/// A kind's name, as `SettingsHostDecl.kind` says it.
#[must_use]
pub fn kind_name(k: Option<Kind>) -> &'static str {
    match k {
        Some(Kind::Tab) => "tab",
        Some(Kind::Page) => "page",
        Some(Kind::Heading) => "heading",
        Some(Kind::Toggle) => "toggle",
        Some(Kind::Choice) => "choice",
        Some(Kind::Slider) => "slider",
        Some(Kind::Button) => "button",
        Some(Kind::Link) => "link",
        Some(Kind::Text) => "text",
        Some(Kind::Line) => "line",
        Some(Kind::Binding) => "binding",
        Some(Kind::Question) => "question",
        None => "unknown",
    }
}

/// The deepest a text's values nest (a text of texts: a list of rows' names).
pub const TEXT_DEPTH: usize = 16;

/// A renderer's text as the mod reads it, `{ key, vars }` (`SettingsHostText`), for `longshot/i18n`'s `t(key, vars)`: a
/// literal is its own key with no values; one made from a format ([`rs::TEXT_SEP`]) its format and values, a value a
/// number, a string as it is, or a text of its own. Anything else in the JSON (a renderer's mistake) is the English alone.
#[must_use]
pub fn text_json(text: &str) -> J {
    // (a binding's inputs, tab-separated, each a text of its own: their keys as they are, `binding` gives them apart)
    if text.contains('\t') {
        let keys: Vec<&str> = text.split('\t').map(|p| rs::text_parts(p).0).collect();
        return json!({ "key": keys.join("\t"), "vars": [] });
    }
    let (english, made) = rs::text_parts(text);
    made.and_then(|m| serde_json::from_str::<J>(m).ok())
        .filter(|j| text_ok(j, 0))
        .map_or_else(|| json!({ "key": english, "vars": [] }), |j| json!({ "key": j["key"], "vars": j["vars"] }))
}

/// Whether `j` is a `{ key, vars }` text whose values are numbers, strings or texts, nested at most [`TEXT_DEPTH`].
fn text_ok(j: &J, depth: usize) -> bool {
    depth <= TEXT_DEPTH
        && j["key"].is_string()
        && j["vars"].as_array().is_some_and(|vs| {
            vs.iter().all(|v| v.is_number() || v.is_string() || (v.is_object() && text_ok(v, depth + 1)))
        })
}

/// A declaration as the mod reads it.
#[must_use]
pub fn decl_json(d: &Decl) -> J {
    use rs::flag;
    json!({
        "key": d.key, "page": d.page, "section": d.section, "kind": kind_name(d.kind), "label": text_json(&d.label),
        "help": text_json(&d.help), "lo": d.lo, "hi": d.hi, "step": d.step, "default": d.default_value,
        "choices": d.choices.iter().map(|c| text_json(c)).collect::<Vec<_>>(),
        "opens": d.opens, "verb": text_json(&d.verb), "confirm": text_json(&d.confirm), "unit": d.unit, "displayScale": J::Null,
        "flags": {
            "restart": d.has(flag::RESTART), "presetExempt": d.has(flag::PRESET_EXEMPT),
            "stopsAtEnds": d.has(flag::STOPS_AT_ENDS), "wraps": d.has(flag::WRAPS),
            "commitOnRelease": d.has(flag::COMMIT_ON_RELEASE), "hints": d.has(flag::HINTS), "game": d.has(flag::GAME),
            "live": d.has(flag::LIVE),
        },
    })
}

/// A row's state as the mod reads it.
#[must_use]
pub fn state_json(s: &State) -> J {
    json!({ "value": s.value, "shown": s.shown, "fixed": s.fixed, "text": text_json(&s.text), "hint": text_json(&s.hint),
        "locked": text_json(&s.locked) })
}

/// Why the renderer does not answer (`None`: it does).
fn closed_why() -> Option<&'static str> {
    (rs::generation() == 0)
        .then_some("The renderer declares no settings (none is running, or it is older than this game's side).")
}

/// A change of a row its mod locked, refused: why, as its row says.
fn locked(r: &MenuRow) -> ApiError {
    ApiError::settings_host("locked", r.locked.clone())
}

fn closed() -> ApiError {
    ApiError::settings_host("closed", closed_why().unwrap_or("The renderer does not answer."))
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

/// A settings service's row's state as the mod reads it: its value as the renderer's row holds it (a choice's `first`
/// plus its index), shown as its `shownIf` says, its value's text and a choice's hint.
fn service_state_json(r: &MenuRow) -> J {
    let index = match &r.value {
        SettingValue::Bool(b) => i64::from(*b),
        SettingValue::Int(i) => *i,
        #[allow(clippy::cast_possible_truncation, reason = "a row's number, far within i64")]
        SettingValue::Number(n) => n.round() as i64,
        _ => 0,
    };
    let value = if matches!(r.kind, SettingKind::Choice { .. }) { index.saturating_add(r.native.first) } else { index };
    let hint = match &r.kind {
        SettingKind::Choice { hints, .. } => {
            usize::try_from(index).ok().and_then(|i| hints.get(i)).copied().unwrap_or("")
        }
        _ => "",
    };
    json!({ "value": value, "shown": r.shown, "fixed": false, "text": text_json(&r.text), "hint": text_json(hint),
        "locked": text_json(&r.locked) })
}

/// A settings service's row's value for the renderer's number `v` (a choice's `first` plus its index), `None` for one
/// it does not take.
fn service_value(r: &MenuRow, v: i64) -> Option<SettingValue> {
    Some(match &r.kind {
        SettingKind::Toggle | SettingKind::Binding { .. } => SettingValue::Bool(v != 0),
        SettingKind::Choice { choices, .. } => {
            let i = v.checked_sub(r.native.first)?;
            (0..i64::try_from(choices.len()).ok()?).contains(&i).then_some(SettingValue::Int(i))?
        }
        SettingKind::Slider { .. } => SettingValue::Int(v),
        #[allow(clippy::cast_precision_loss, reason = "a whole number the menu set, far within f64's")]
        SettingKind::Number { .. } => SettingValue::Number(v as f64),
        SettingKind::Button => SettingValue::None,
        _ => return None,
    })
}

/// The text of a settings service's row's value `v` (the renderer's number), as its row shows it.
fn service_text(r: &MenuRow, v: i64) -> String {
    match &r.kind {
        SettingKind::Toggle | SettingKind::Binding { .. } => if v != 0 { "On" } else { "Off" }.to_owned(),
        SettingKind::Choice { choices, .. } => usize::try_from(v.saturating_sub(r.native.first))
            .ok()
            .and_then(|i| choices.get(i))
            .map_or_else(String::new, |c| (*c).to_owned()),
        #[allow(clippy::cast_precision_loss, reason = "a whole number the menu set, far within f64's")]
        SettingKind::Slider { .. } | SettingKind::Number { .. } => {
            r.format.value_text(v as f64, SettingValue::Int(v) == r.default)
        }
        _ => String::new(),
    }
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
        "upscaler": rs::upscaler().map(rs::Upscaler::id),
        "menuOpen": host_sys::settings_link::menu_open(),
    })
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
            Target::Row(v) => rs::set(renderer_key("output_res"), *v) == 1,
            Target::Field(text) => rs::put_text(renderer_key("custom_output_size"), text),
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
        let want = self.settings_host.borrow().flow.should_ask(&self.restart_pending());
        let mut sv = self.settings_host.borrow_mut();
        if want != sv.flow.held && link::action(link::Action::HoldClose(want)) == 1 {
            sv.flow.held = want;
        }
    }

    /// The settings service's placed row of `key`.
    /// Whether `key` is a binding (the Controls grid's): the settings service's row, else the renderer's.
    fn is_binding(&self, key: &str) -> bool {
        match self.service_row(key) {
            Some(r) => matches!(r.kind, SettingKind::Binding { .. }),
            None => rs::list().1.iter().any(|d| d.key == renderer_key(key) && d.kind == Some(Kind::Binding)),
        }
    }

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
        let sv = self.settings_host.get_mut();
        sv.take();
        let ready = sv.ready.as_ref().map_or(0, |r| r.0);
        let now = (generation_of(&self.settings.borrow().menu().rows()), host_sys::settings_link::menu_open(), ready);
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
        let why = closed_why();
        let ops: &[&str] = if why.is_some() {
            &[]
        } else {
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
            "upscaler": rs::upscaler().map(rs::Upscaler::id),
        }))
    }

    fn decls(&self, _cx: &mut CallCx<'_>) -> ApiResult<Json> {
        // (never waits: the answer read off the script's thread, else "not ready" and `changed` once it is)
        let rows = self.menu_rows();
        let generation = generation_of(&rows);
        let mut sv = self.settings_host.borrow_mut();
        sv.take();
        if let Some((g, answer)) = &sv.ready
            && *g == generation
        {
            return answer.clone();
        }
        sv.start(rows);
        if sv.take()   // (the fake renderer's: read here at once unless held)
            && let Some((g, answer)) = &sv.ready
            && *g == generation
        {
            return answer.clone();
        }
        Json::from_value(&json!({ "generation": generation, "decls": [], "ready": false }))
    }

    fn rows(&self, _cx: &mut CallCx<'_>, keys: &Json) -> ApiResult<Json> {
        let keys = list_of(keys, "keys")?;
        let keys = keys
            .iter()
            .map(|k| k.as_str().ok_or_else(|| ApiError::argument("keys: each a row's key, a string")))
            .collect::<ApiResult<Vec<&str>>>()?;
        // (one call to the renderer for them all: one hold of its menu's lock, not one a row; a row the renderer has
        // none of is the settings service's)
        let theirs: Vec<&str> = keys.iter().map(|k| renderer_key(k)).collect();
        let states = rs::states(&theirs);
        let mut service: Option<Arc<Vec<MenuRow>>> = None;
        let out = keys
            .iter()
            .zip(&states)
            .map(|(k, st)| match st {
                _ if super::recordings::owns(k) => {
                    self.settings_host.borrow_mut().recordings.state(k).unwrap_or(J::Null)
                }
                Some(st) => {
                    let mut j = state_json(st);
                    // (a game row the renderer mirrors: locked as its mod says, over the mirror's)
                    let rows = service.get_or_insert_with(|| self.menu_rows());
                    if let Some(r) = rows.iter().find(|r| r.key == *k && placed(r) && !r.locked.is_empty()) {
                        j["locked"] = text_json(&r.locked);
                    }
                    j
                }
                None => {
                    let rows = service.get_or_insert_with(|| self.menu_rows());
                    rows.iter().find(|r| r.key == *k && placed(r)).map_or(J::Null, service_state_json)
                }
            })
            .collect();
        Json::from_value(&J::Array(out))
    }

    fn texts(&self, _cx: &mut CallCx<'_>, key: &str, values: &Json) -> ApiResult<Json> {
        let values = list_of(values, "values")?;
        let mut out = Vec::with_capacity(values.len());
        for v in &values {
            let v = int_of(v).ok_or_else(|| ApiError::argument("values: each a whole number"))?;
            let said = rs::text(renderer_key(key), v);
            let said = if said.is_empty() {
                self.service_row(key).map_or(said, |r| service_text(&r, i64::from(v)))
            } else {
                said
            };
            out.push(text_json(&said));
        }
        Json::from_value(&J::Array(out))
    }

    fn set(&self, _cx: &mut CallCx<'_>, key: &str, value: i64, promise: Promise) -> ApiResult<()> {
        if closed_why().is_some() {
            promise.reject(closed());
            return Ok(());
        }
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
        if key == "output_res" && self.preview_asked(Target::Row(v), &rs::text(renderer_key(key), v)) {
            promise.resolve(Value::Bool(true));
            return Ok(());
        }
        let r = rs::set(renderer_key(key), v);
        if r == 0
            && let Some(row) = self.service_row(key)
        {
            // (a row the renderer has none of: the settings service's, set as the player sets it)
            match service_value(&row, i64::from(v)) {
                Some(value) => {
                    self.settings.borrow().menu().set(&row.mod_id, &row.key, value);
                    promise.resolve(Value::Bool(true));
                }
                None => {
                    promise.reject(ApiError::settings_host("off_step", "No step of this setting reaches that value."))
                }
            }
            return Ok(());
        }
        settle_set(r, key, promise);
        Ok(())
    }

    fn press(&self, _cx: &mut CallCx<'_>, key: &str, promise: Promise) -> ApiResult<()> {
        let lock = self.service_row(key).filter(|r| !r.locked.is_empty());
        if closed_why().is_some() {
            promise.reject(closed());
        } else if let Some(row) = lock {
            promise.reject(locked(&row));
        } else if super::recordings::owns(key) {
            let drift = self.service_row("drift_correction").map_or(1, |r| match r.value {
                SettingValue::Int(i) => i,
                _ => 1,
            });
            self.settings_host.borrow_mut().recordings.press(key, super::recordings::sync_of(drift));
            promise.resolve(Value::Bool(true));
        } else if rs::press(renderer_key(key)) {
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
        if closed_why().is_some() {
            promise.reject(closed());
        } else if (key == "custom_output_size" && self.preview_asked(Target::Field(text.to_owned()), text))
            || rs::put_text(renderer_key(key), text)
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
        if closed_why().is_some() {
            promise.reject(closed());
            return Ok(());
        }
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
        if closed_why().is_some() {
            promise.reject(closed());
            return Ok(());
        }
        let v = bind::value(slot, code) | if swap { bind::SWAP } else { 0 };
        settle_set(rs::set(key, v), key, promise);
        Ok(())
    }
}

/// Whether a `set` of `v` is one (a binding's input is `bind`'s alone, its slot bits never a set's value).
fn set_takes(binding: bool, v: i32) -> bool {
    !(binding && v & (bind::ASK | bind::SWAP) != 0)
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
    fn a_negative_value_is_a_rows_and_a_slots_bits_only_a_bindings() {
        assert!(set_takes(false, -1), "the Frame rate cap's Uncapped, -1: a choice's value, not a binding's slot");
        assert!(set_takes(false, 6));
        assert!(!set_takes(true, -1), "a binding's set with the slot bits is bind's");
        assert!(!set_takes(true, bind::ASK | 3));
        assert!(set_takes(true, 3));
    }

    use super::*;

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

    #[test]
    fn a_declaration_reads_as_the_mod_sees_it() {
        let d = Decl {
            key: "vsync".into(),
            page: "graphics".into(),
            kind: Some(Kind::Toggle),
            label: "VSync".into(),
            hi: 1,
            step: 1,
            choices: vec!["Off".into(), "On".into()],
            flags: rs::flag::RESTART,
            ..Decl::default()
        };
        let j = decl_json(&d);
        assert_eq!(j["kind"], "toggle");
        assert_eq!(j["label"], json!({ "key": "VSync", "vars": [] }), "a literal: its own key");
        assert_eq!(j["choices"][1], json!({ "key": "On", "vars": [] }));
        assert_eq!(j["flags"]["restart"], true);
        assert_eq!(j["flags"]["wraps"], false);
        assert_eq!(j["unit"], J::Null, "no unit: texts of its own");
        let slider = Decl { kind: Some(Kind::Slider), unit: Some("%".into()), ..Decl::default() };
        assert_eq!(decl_json(&slider)["unit"], "%", "a slider's unit, the renderer's");
        assert_eq!(decl_json(&Decl { unit: Some(String::new()), ..slider })["unit"], "", "the number alone");
    }

    #[test]
    fn a_text_made_from_a_format_reads_as_its_key_and_values() {
        let made = "3 of 9\u{1f}{\"key\":\"%d of %d\",\"vars\":[3,9]}";
        assert_eq!(text_json(made), json!({ "key": "%d of %d", "vars": [3, 9] }), "never the finished English");
        let nested =
            "F7 is used by Jump.\u{1f}{\"key\":\"%s is used by %s.\",\"vars\":[\"F7\",{\"key\":\"Jump\",\"vars\":[]}]}";
        assert_eq!(
            text_json(nested)["vars"][1],
            json!({ "key": "Jump", "vars": [] }),
            "a value that is a text of its own"
        );
        assert_eq!(text_json(""), json!({ "key": "", "vars": [] }));
        // (a renderer's broken text: its English, as a literal)
        assert_eq!(text_json("Hi\u{1f}{not json"), json!({ "key": "Hi", "vars": [] }));
        assert_eq!(text_json("Hi\u{1f}{\"key\":\"%d\",\"vars\":[true]}"), json!({ "key": "Hi", "vars": [] }));
        let deep = (0..=TEXT_DEPTH + 1)
            .fold(json!({ "key": "x", "vars": [] }), |inner, _| json!({ "key": "%s", "vars": [inner] }));
        assert_eq!(text_json(&format!("x\u{1f}{deep}")), json!({ "key": "x", "vars": [] }), "nested too deep");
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
        let s = service_state_json(&r);
        assert_eq!(s["locked"], json!({ "key": "Visit an area with simulated turf to tune it.", "vars": [] }));
        assert_eq!(s["value"], 64, "the value unscaled");
        assert_eq!(service_text(&r, 125), "12.5m", "a value's text scaled");
        let plain = MenuRow { format: crate::settings::Format::PLAIN, locked: String::new(), ..r };
        assert_eq!(service_decl_json(&plain, None)["displayScale"], J::Null);
        assert_eq!(service_state_json(&plain)["locked"], json!({ "key": "", "vars": [] }));
    }

    #[test]
    fn a_rows_state_and_a_bindings_inputs_are_keys() {
        let s =
            State { text: "75%\u{1f}{\"key\":\"%d%%\",\"vars\":[75]}".into(), hint: "Off".into(), ..State::default() };
        let j = state_json(&s);
        assert_eq!(j["text"], json!({ "key": "%d%%", "vars": [75] }));
        assert_eq!(j["hint"], json!({ "key": "Off", "vars": [] }));
        assert_eq!(j["locked"], json!({ "key": "", "vars": [] }));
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
        assert_eq!(
            binding_json(None, hb::SPRINT, 0)["toggle"],
            json!({ "key": "On", "vars": [] }),
            "Sprint's, by default"
        );
    }
}
