//! `longshot/settings-host`: the Insert menu's settings as the renderer declares them, for the system mod that draws
//! the menu (`system/menu`, TypeScript): the declarations, each row's state and its values' texts, and the player's
//! changes made by key (`host_sys::renderer_settings`, `docs/dev/reference/settings-declarations.md`). Data only: the
//! mod draws everything. Its permission, `settings.host`, is a system mod's alone.
//!
//! A change settles its Promise at once with the renderer's answer; the engine hands it to the mod at the next acquire
//! phase. `changed` fires when the declarations' generation moves on or the menu opens or closes.

use game_sites::MainThread;
use host_sys::renderer_settings::{self as rs, Binding, Decl, Kind, State, bind};
use serde_json::{Value as J, json};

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
}

/// `decls`'s answer, written; or why it could not be.
type Answer = Result<Json, ApiError>;

/// The declarations read now, as `decls` answers them.
fn read_decls() -> (u64, Answer) {
    let (generation, decls) = rs::list();
    let list: Vec<J> = decls.iter().map(decl_json).collect();
    (generation, Json::from_value(&json!({ "generation": generation, "decls": list, "ready": true })))
}

impl SettingsHostService {
    /// A read of the declarations started, unless one is under way.
    fn start(&mut self) {
        if self.building.is_some() {
            return;
        }
        let (tx, rx) = std::sync::mpsc::channel();
        if rs::READ_OFF_THREAD {
            let spawned = std::thread::Builder::new().name("settings-host decls".into()).spawn(move || {
                let _ = tx.send(read_decls());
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
            self.ready = Some(read_decls());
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

/// A declaration as the mod reads it.
#[must_use]
pub fn decl_json(d: &Decl) -> J {
    use rs::flag;
    json!({
        "key": d.key, "page": d.page, "section": d.section, "kind": kind_name(d.kind), "label": d.label,
        "help": d.help, "lo": d.lo, "hi": d.hi, "step": d.step, "default": d.default_value, "choices": d.choices,
        "opens": d.opens, "verb": d.verb, "confirm": d.confirm,
        // (the confirm dialog's words, the old drawing's: "" for the presenter's own)
        "confirmTitle": if d.confirm.is_empty() { String::new() } else { rs::text(&d.key, rs::dialog::TITLE) },
        "confirmYes": if d.confirm.is_empty() { String::new() } else { rs::text(&d.key, rs::dialog::YES) },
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
    json!({ "value": s.value, "shown": s.shown, "fixed": s.fixed, "text": s.text, "hint": s.hint, "locked": s.locked })
}

/// Why the renderer does not answer (`None`: it does).
fn closed_why() -> Option<&'static str> {
    (rs::generation() == 0)
        .then_some("The renderer declares no settings (none is running, or it is older than this game's side).")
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

/// A binding's state as the mod reads it, with the gamepad's inputs it takes.
fn binding_json(d: &Decl, s: &State) -> J {
    let b = Binding::parse(&s.text);
    let inputs: Vec<J> = if b.pad.is_some() {
        (d.lo..=d.hi)
            .take(64)
            .filter_map(|c| u16::try_from(c).ok().map(|code| (c, code)))
            .map(|(c, code)| json!({ "code": c, "name": rs::text(&d.key, bind::value(bind::PAD[0], Some(code))) }))
            .collect()
    } else {
        Vec::new()
    };
    json!({ "pad": b.pad, "keys": b.keys, "toggle": b.toggle, "isDefault": s.value != 0, "inputs": inputs,
        "swapTitle": rs::text(&d.key, rs::dialog::SWAP_TITLE), "swapYes": rs::text(&d.key, rs::dialog::SWAP_YES) })
}

impl Services {
    /// `settingsHost.changed`, when the generation moved on or the menu opened or closed (the acquire phase, after
    /// the game's moments). Nothing is read while no mod holds `settings.host`.
    pub(crate) fn settings_host_step(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        if !self.held_by_any("settings.host") {
            return;
        }
        let sv = self.settings_host.get_mut();
        sv.take();
        let ready = sv.ready.as_ref().map_or(0, |r| r.0);
        let now = (rs::generation(), host_sys::options::renderer(MENU_OPEN, 0) != 0, ready);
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
            &["decls", "rows", "texts", "set", "press", "putText", "binding", "bindQuestion", "bind"]
        };
        Json::from_value(&json!({
            "channel": why.is_none(), "why": why, "ops": ops, "generation": rs::generation(),
            "menuOpen": host_sys::options::renderer(MENU_OPEN, 0) != 0,
            "upscaler": rs::upscaler().map(rs::Upscaler::id),
        }))
    }

    fn decls(&self, _cx: &mut CallCx<'_>) -> ApiResult<Json> {
        // (never waits: the answer read off the script's thread, else "not ready" and `changed` once it is)
        let generation = rs::generation();
        let mut sv = self.settings_host.borrow_mut();
        sv.take();
        if let Some((g, answer)) = &sv.ready
            && *g == generation
        {
            return answer.clone();
        }
        sv.start();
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
        // (one call to the renderer for them all: one hold of its menu's lock, not one a row)
        let out = rs::states(&keys).iter().map(|s| s.as_ref().map_or(J::Null, state_json)).collect();
        Json::from_value(&J::Array(out))
    }

    fn texts(&self, _cx: &mut CallCx<'_>, key: &str, values: &Json) -> ApiResult<Json> {
        let values = list_of(values, "values")?;
        let mut out = Vec::with_capacity(values.len());
        for v in &values {
            let v = int_of(v).ok_or_else(|| ApiError::argument("values: each a whole number"))?;
            out.push(J::String(rs::text(key, v)));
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
        // (a binding's slot is bind's, never a set's: its bits would name a slot)
        if v & (bind::ASK | bind::SWAP) != 0 {
            return Err(ApiError::argument(format!("value {value}: a binding's inputs are bound with bind()")));
        }
        settle_set(rs::set(key, v), key, promise);
        Ok(())
    }

    fn press(&self, _cx: &mut CallCx<'_>, key: &str, promise: Promise) -> ApiResult<()> {
        if closed_why().is_some() {
            promise.reject(closed());
        } else if rs::press(key) {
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
        } else if rs::put_text(key, text) {
            promise.resolve(Value::Bool(true));
        } else {
            promise.reject(ApiError::settings_host("unknown_row", format!("The menu took no text of \"{key}\".")));
        }
        Ok(())
    }

    fn binding(&self, _cx: &mut CallCx<'_>, key: &str) -> ApiResult<Json> {
        let (_, decls) = rs::list();
        let Some(d) = decls.iter().find(|d| d.key == key && d.kind == Some(Kind::Binding)) else {
            return Ok(Json::null());
        };
        let Some(s) = rs::state(key) else { return Ok(Json::null()) };
        Json::from_value(&binding_json(d, &s))
    }

    fn bind_question(&self, _cx: &mut CallCx<'_>, key: &str, slot: i64, input: &Json) -> ApiResult<String> {
        let (slot, code) = input_code(slot, input)?;
        Ok(rs::text(key, bind::value(slot, code) | bind::ASK))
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

#[cfg(test)]
mod tests {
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
        assert_eq!(j["choices"][1], "On");
        assert_eq!(j["flags"]["restart"], true);
        assert_eq!(j["flags"]["wraps"], false);
    }
}
