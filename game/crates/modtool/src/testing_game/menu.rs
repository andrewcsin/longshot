//! The fake game's Insert menu, for the tests of the system mods that draw it (`game/mods/menu`, `game/mods/mods-tab`):
//! the renderer's settings declarations a test gives (`host_sys::fake::settings`, under `longshot/settings-host`), and
//! a Mods tab a test gives (the host part `ModsTabHost`, under `longshot/mods-host`), with what the mod asked of each.

use std::sync::{Arc, Mutex, PoisonError};

use api::loader::{Edit, Page, PageStatus, TabRow, TabSnapshot};
use api::perms::PermissionRow;
use api::services::host::{CheatLine, ModsTabHost};
use host_sys::renderer_settings::{Decl, Kind, State};
use serde_json::{Value as J, json};

/// A kind by the name `SettingsHostDecl.kind` gives it.
fn kind_of(name: &str) -> Option<Kind> {
    Some(match name {
        "tab" => Kind::Tab,
        "page" => Kind::Page,
        "heading" => Kind::Heading,
        "toggle" => Kind::Toggle,
        "choice" => Kind::Choice,
        "slider" => Kind::Slider,
        "button" => Kind::Button,
        "link" => Kind::Link,
        "text" => Kind::Text,
        "line" => Kind::Line,
        "binding" => Kind::Binding,
        "question" => Kind::Question,
        _ => return None,
    })
}

fn text(v: &J, k: &str) -> String {
    v.get(k).and_then(J::as_str).unwrap_or_default().to_owned()
}

/// A renderer's text a test gives: a string (a literal, its own key), or `{ key, vars }`, a text made from a format,
/// written as the renderer writes one (its key for its English, then `TEXT_SEP` and the JSON: `gpu/vk/menu_text.h`).
fn said_of(v: &J) -> String {
    match v {
        J::String(s) => s.clone(),
        J::Object(o) => {
            let key = o.get("key").and_then(J::as_str).unwrap_or_default();
            let made = json!({ "key": key, "vars": o.get("vars").cloned().unwrap_or_else(|| json!([])) });
            format!("{key}{}{made}", host_sys::renderer_settings::TEXT_SEP)
        }
        _ => String::new(),
    }
}

fn said(v: &J, k: &str) -> String {
    v.get(k).map(said_of).unwrap_or_default()
}

fn int(v: &J, k: &str, otherwise: i32) -> i32 {
    v.get(k).and_then(J::as_i64).and_then(|n| i32::try_from(n).ok()).unwrap_or(otherwise)
}

/// `game.menu.declare(decls)`: the renderer's declarations from now on (a toggle 0 to 1, a choice or slider 0 to 3
/// unless given), every row with a value shown at its default.
pub fn declare(a: &J) -> Result<J, String> {
    let list = a.as_array().ok_or("declare(decls): a list of declarations")?;
    let mut decls = Vec::with_capacity(list.len());
    for d in list {
        let kind = kind_of(&text(d, "kind"));
        let hi = match kind {
            Some(Kind::Toggle) => 1,
            Some(Kind::Choice | Kind::Slider) => 3,
            _ => 0,
        };
        let choices =
            d.get("choices").and_then(J::as_array).map(|c| c.iter().map(said_of).collect()).unwrap_or_default();
        decls.push(Decl {
            key: text(d, "key"),
            page: text(d, "page"),
            section: text(d, "section"),
            kind,
            label: said(d, "label"),
            help: said(d, "help"),
            lo: int(d, "lo", 0),
            hi: int(d, "hi", hi),
            step: int(d, "step", 1),
            default_value: int(d, "default", 0),
            choices,
            opens: text(d, "opens"),
            verb: said(d, "verb"),
            confirm: said(d, "confirm"),
            flags: int(d, "flags", 0),
            unit: d.get("unit").and_then(J::as_str).map(str::to_owned),
        });
    }
    host_sys::fake::settings::put(decls);
    Ok(J::Null)
}

/// `game.menu.setRow(key, state)`.
pub fn set_row(a: &J) -> Result<J, String> {
    let key = text(a, "key");
    let s = a.get("state").ok_or("setRow(key, state)")?;
    let b = |k: &str, d: bool| s.get(k).and_then(J::as_bool).unwrap_or(d);
    host_sys::fake::settings::put_state(
        &key,
        State {
            value: int(s, "value", 0),
            shown: b("shown", true),
            fixed: b("fixed", false),
            text: said(s, "text"),
            hint: said(s, "hint"),
            locked: said(s, "locked"),
        },
    );
    Ok(J::Null)
}

/// `game.menu.setText(key, value, text)`.
pub fn set_text(a: &J) -> Result<J, String> {
    host_sys::fake::settings::put_text_of(&text(a, "key"), int(a, "value", 0), &said(a, "text"));
    Ok(J::Null)
}

/// `game.menu.setRecordings({ files?, mode?, started?, held?, diverged?, frame?, end?, syncs?, largest?, path?, why?,
/// playAnswer? })`: the host's input recordings (`host_sys::movies`).
pub fn set_recordings(a: &J) -> Result<J, String> {
    use host_sys::movies::{Status, fake};
    let n = |k: &str| a.get(k).and_then(J::as_u64).and_then(|v| u32::try_from(v).ok()).unwrap_or(0);
    let b = |k: &str| a.get(k).and_then(J::as_bool).unwrap_or(false);
    fake::set_files(
        a.get("files")
            .and_then(J::as_array)
            .map(|l| l.iter().filter_map(J::as_str).map(str::to_owned).collect())
            .unwrap_or_default(),
    );
    #[allow(clippy::cast_possible_truncation, reason = "a test's metres, far within f32")]
    fake::set_status(Status {
        mode: int(a, "mode", 0),
        started: b("started"),
        held: b("held"),
        diverged: b("diverged"),
        frame: n("frame"),
        end: n("end"),
        syncs: n("syncs"),
        largest: a.get("largest").and_then(J::as_f64).unwrap_or(0.0) as f32,
        path: text(a, "path"),
        why: text(a, "why"),
    });
    fake::set_play_answer(int(a, "playAnswer", 1));
    Ok(J::Null)
}

/// `game.menu.setBinding(key, { pad?: [code, code], keys?: [vk, vk], isDefault? })`: a control's inputs as the host
/// holds them (`host_sys::bindings`).
pub fn set_binding(a: &J) -> Result<J, String> {
    use host_sys::bindings::{self as hb, Set, fake};
    let key = text(a, "key");
    let button = hb::button_of(&key).ok_or_else(|| format!("setBinding({key:?}): no control of that key"))?;
    let b = a.get("binding").ok_or("setBinding(key, binding)")?;
    for (set, field, none) in [(Set::Pad, "pad", -1), (Set::Key, "keys", 0)] {
        for slot in 0..2 {
            let code = b.get(field).and_then(|l| l.get(slot)).and_then(J::as_i64).and_then(|n| i32::try_from(n).ok());
            fake::bind(set, button, i32::try_from(slot).unwrap_or(0), code.unwrap_or(none));
        }
    }
    fake::set_default(button, b.get("isDefault").and_then(J::as_bool).unwrap_or(true));
    Ok(J::Null)
}

/// The settings a restart applies, as a test gave them (`game.menu.status({ restart })`).
static RESTART: Mutex<Vec<String>> = Mutex::new(Vec::new());

/// The fake game's settings at its start: none of its own, the restart's list the test's (`"mods"` the mods changed).
pub struct FakeAtStart;

impl api::services::host::SettingsAtStart for FakeAtStart {
    fn int_at_start(&self, _key: &str) -> Option<i64> {
        None
    }

    fn changed_since_start(&self, _keys: &[&str]) -> Vec<String> {
        RESTART.lock().unwrap_or_else(PoisonError::into_inner).iter().filter(|k| *k != "mods").cloned().collect()
    }

    fn mods_changed(&self) -> bool {
        RESTART.lock().unwrap_or_else(PoisonError::into_inner).iter().any(|k| k == "mods")
    }
}

/// `game.menu.status({ question?, previewSeconds?, restart?: [keys], micState?, micLevels?: [in, out] })`: what the
/// renderer does now (`settingsHost.status`), and the settings a restart applies, from now on; null: none (a renderer
/// that gives no status).
pub fn status(a: &J) -> Result<J, String> {
    *RESTART.lock().unwrap_or_else(PoisonError::into_inner) = a
        .get("restart")
        .and_then(J::as_array)
        .map(|l| l.iter().filter_map(J::as_str).map(str::to_owned).collect())
        .unwrap_or_default();
    if a.is_null() {
        // (no status: the menu's language with it, unless the test gave one)
        let lang = LANG.lock().unwrap_or_else(PoisonError::into_inner).clone();
        host_sys::settings_link::fake_set(None, (!lang.is_empty()).then(|| with_lang(Default::default(), &lang)));
        return Ok(J::Null);
    }
    let levels = a.get("micLevels").and_then(J::as_array);
    let level =
        |i: usize| levels.and_then(|l| l.get(i)).and_then(J::as_i64).and_then(|n| i32::try_from(n).ok()).unwrap_or(0);
    let question = match a.get("question").and_then(J::as_str).unwrap_or("") {
        "restart" => 1,
        "keep" => 2,
        _ => 0,
    };
    let st = host_sys::settings_link::LsRendererStatus {
        question,
        preview_seconds: int(a, "previewSeconds", 0),
        mic_state: int(a, "micState", 0),
        mic_levels: [level(0), level(1)],
        ..Default::default()
    };
    let lang = LANG.lock().unwrap_or_else(PoisonError::into_inner).clone();
    host_sys::settings_link::fake_set(None, Some(with_lang(st, &lang)));
    Ok(J::Null)
}

/// The menu's language the test gave (`game.menu.setLang`), "" none: kept in every status the test gives after.
static LANG: Mutex<String> = Mutex::new(String::new());

/// The status with the menu's language in it (its code cut to the field, NUL-ended).
fn with_lang(
    mut st: host_sys::settings_link::LsRendererStatus,
    lang: &str,
) -> host_sys::settings_link::LsRendererStatus {
    let n = lang.len().min(st.menu_lang.len() - 1);
    st.menu_lang = [0; 16];
    st.menu_lang[..n].copy_from_slice(&lang.as_bytes()[..n]);
    st
}

/// `game.menu.setLang(code)`: the menu's language, as the renderer's status gives it (`longshot/i18n` reads it there).
pub fn set_lang(a: &J) -> Result<J, String> {
    let code = a.as_str().ok_or("setLang(code): a language code")?.to_owned();
    let st = host_sys::settings_link::status().unwrap_or_default();
    host_sys::settings_link::fake_set(None, Some(with_lang(st, &code)));
    *LANG.lock().unwrap_or_else(PoisonError::into_inner) = code;
    Ok(J::Null)
}

/// The renderer's question's answers the mod gave (`settingsHost.answer`), in order: `"answer 0"`, `"answer 1"`.
static ANSWERS: Mutex<Vec<String>> = Mutex::new(Vec::new());
/// What the mod asked of the host's recordings, in order.
static MOVIES: Mutex<Vec<String>> = Mutex::new(Vec::new());

/// What the mod asked of the renderer, in order (`"set <key> <value>"`, `"press <key>"`, `"text <key> <text>"`), then
/// its question's answers (`"answer <0|1>"`).
#[must_use]
pub fn asked() -> J {
    let mut answers = ANSWERS.lock().unwrap_or_else(PoisonError::into_inner);
    for a in host_sys::settings_link::fake_take_actions() {
        if let Some(v) = a.strip_prefix("Answer(").and_then(|v| v.strip_suffix(')')) {
            answers.push(format!("answer {v}"));
        }
    }
    let mut out = host_sys::fake::settings::asked();
    out.extend(answers.iter().cloned());
    // (what the Play recording page asked of the host's recordings: `record 1`, `play <path> <sync>`, `stop`)
    let mut movies = MOVIES.lock().unwrap_or_else(PoisonError::into_inner);
    movies.extend(host_sys::movies::fake::take_asked());
    out.extend(movies.iter().cloned());
    json!(out)
}

/// How often the mod read the renderer's settings: `{ decls, rows, texts }` (a row each, a value each).
#[must_use]
pub fn reads() -> J {
    let [decls, rows, texts] = host_sys::fake::settings::reads();
    json!({ "decls": decls, "rows": rows, "texts": texts })
}

// ---- the Mods tab ----

#[derive(Default)]
struct Tab {
    snap: Arc<TabSnapshot>,
    builder: bool,
    safe_start: u8,
    edits: Vec<String>,
    cheats: Vec<CheatLine>,
}

static TAB: Mutex<Option<Tab>> = Mutex::new(None);

fn with<R>(f: impl FnOnce(&mut Tab) -> R) -> R {
    f(TAB.lock().unwrap_or_else(PoisonError::into_inner).get_or_insert_with(Tab::default))
}

/// A new game's tab: empty, and no answers given yet.
pub fn reset() {
    host_sys::settings_link::fake_set(None, None);
    let _ = host_sys::settings_link::fake_take_actions();
    RESTART.lock().unwrap_or_else(PoisonError::into_inner).clear();
    LANG.lock().unwrap_or_else(PoisonError::into_inner).clear();
    ANSWERS.lock().unwrap_or_else(PoisonError::into_inner).clear();
    MOVIES.lock().unwrap_or_else(PoisonError::into_inner).clear();
    *TAB.lock().unwrap_or_else(PoisonError::into_inner) = None;
}

/// The fake game's Mods tab.
pub struct FakeModsTab;

impl ModsTabHost for FakeModsTab {
    fn snapshot(&self, _reading: bool) -> Arc<TabSnapshot> {
        with(|t| Arc::clone(&t.snap))
    }

    fn builder(&self) -> bool {
        with(|t| t.builder)
    }

    fn safe_start(&self) -> u8 {
        with(|t| t.safe_start)
    }

    fn edit(&self, e: Edit) {
        let s = match e {
            Edit::Switch { id, on } => format!("switch {id} {}", if on { "on" } else { "off" }),
            Edit::Move { id, up } => format!("move {id} {}", if up { "up" } else { "down" }),
            Edit::Setting { id, key, json } => format!("setting {id} {key} {}", json.as_deref().unwrap_or("null")),
            Edit::Permission { id, name, on } => format!("permission {id} {name} {}", if on { "on" } else { "off" }),
            Edit::ProfileChanged => "profileChanged".to_owned(),
            Edit::Restart { id } => format!("restart {id}"),
            Edit::Accept { id } => format!("accept {id}"),
            Edit::Command { id, command, args } => format!("command {id} {command} {args}"),
            Edit::Hud { id, key, place } => {
                format!("hud {id} {key} {}", api::services::mods_host::place_name(place))
            }
            Edit::Answer { serial, allow } => format!("answer {serial} {}", if allow { "allow" } else { "deny" }),
        };
        with(|t| t.edits.push(s));
    }

    fn reload_map(&self) -> bool {
        with(|t| {
            let offered = t.snap.reload.paths > 0 && !t.snap.reload.busy;
            if offered {
                t.edits.push("reloadMap".to_owned());
            }
            offered
        })
    }

    fn restart(&self) {
        with(|t| t.edits.push("restartToApply".to_owned()));
    }

    fn cheats(&self) -> Vec<CheatLine> {
        with(|t| t.cheats.clone())
    }

    fn cheat_set(&self, index: usize, on: bool) {
        with(|t| {
            t.edits.push(format!("cheat {index} {}", if on { "on" } else { "off" }));
            if let Some(c) = t.cheats.get_mut(index) {
                c.on = on;
            }
        });
    }
}

fn status_of(name: &str) -> PageStatus {
    match name {
        "off" => PageStatus::Off,
        "starting" => PageStatus::Starting,
        "waiting" => PageStatus::Waiting,
        "stopped" => PageStatus::Stopped,
        "failed" => PageStatus::Failed,
        "notLoaded" => PageStatus::NotLoaded,
        "cannot" => PageStatus::Cannot,
        "files" => PageStatus::Files,
        _ => PageStatus::Running,
    }
}

/// `game.modsTab.put(tab)`: the tab from now on. Each mod `{ id, name?, enabled?, system?, required?, live?, detail?,
/// note?, listNoted?, folder? (the id's last part by default), warning?, asks?, build?, dependents?, cheatsFolder?, page?: { state?, status?, version?, author?, canRestart?,
/// changes? } }` (a mod with a page by default); and `changed`, `rebuild`, `listBad`, `builder`, `safeStart`, `reload: { paths,
/// busy, why }`, `cheats: [{ name, folder, note?, kind, on }]`.
pub fn put(a: &J) -> Result<J, String> {
    let b = |v: &J, k: &str| v.get(k).and_then(J::as_bool);
    let list = |v: &J, k: &str| -> Vec<String> {
        v.get(k)
            .and_then(J::as_array)
            .map(|l| l.iter().filter_map(J::as_str).map(str::to_owned).collect())
            .unwrap_or_default()
    };
    let mut rows = Vec::new();
    for m in a.get("mods").and_then(J::as_array).into_iter().flatten() {
        let id = text(m, "id");
        let enabled = b(m, "enabled").unwrap_or(true);
        let live = b(m, "live").unwrap_or(true);
        let page = match m.get("page") {
            Some(J::Null) => None,
            p => {
                let p = p.cloned().unwrap_or(J::Null);
                let name = m.get("name").and_then(J::as_str).unwrap_or(&id).to_owned();
                Some(Page {
                    id: id.clone(),
                    name,
                    version: p.get("version").and_then(J::as_str).unwrap_or("1.0.0").to_owned(),
                    author: text(&p, "author"),
                    state: text(&p, "state"),
                    status: status_of(&text(&p, "status")),
                    live,
                    can_restart: b(&p, "canRestart").unwrap_or(false),
                    settings: Vec::new(),
                    debug_key: None,
                    // (each { name, granted?, optional?, names? }: its words and risk the schema's)
                    permissions: p
                        .get("permissions")
                        .and_then(J::as_array)
                        .into_iter()
                        .flatten()
                        .map(|q| {
                            let name = text(q, "name");
                            let info = api::manifest::permission::info(&name);
                            let optional = b(q, "optional").unwrap_or(false);
                            PermissionRow {
                                optional,
                                told: info.as_ref().map_or("", |i| i.told),
                                risk: info.as_ref().map_or("high", api::perms::risk_name),
                                granted: b(q, "granted").unwrap_or(true),
                                switchable: optional,
                                names: list(q, "names"),
                                name,
                            }
                        })
                        .collect(),
                    changes: text(&p, "changes"),
                })
            }
        };
        rows.push(TabRow {
            id: id.clone(),
            detail: text(m, "detail"),
            note: text(m, "note"),
            list_noted: b(m, "listNoted").unwrap_or(false),
            folder: m
                .get("folder")
                .and_then(J::as_str)
                .map_or_else(|| id.rsplit('/').next().unwrap_or_default().to_owned(), str::to_owned),
            enabled,
            live,
            system: b(m, "system").unwrap_or(false),
            required: b(m, "required").unwrap_or(false),
            asks: b(m, "asks").unwrap_or(false),
            warning: text(m, "warning"),
            build: b(m, "build").unwrap_or(false),
            dependents: list(m, "dependents"),
            page,
            modules: text(m, "modules"),
            cheats_folder: text(m, "cheatsFolder"),
        });
    }
    let reload = a.get("reload").cloned().unwrap_or(J::Null);
    let snap = TabSnapshot {
        rows,
        changed: a.get("changed").and_then(J::as_u64).unwrap_or(0),
        rebuild: list(a, "rebuild"),
        list_bad: b(a, "listBad").unwrap_or(false),
        reload: api::services::reload::Offer {
            paths: reload.get("paths").and_then(J::as_u64).and_then(|n| u32::try_from(n).ok()).unwrap_or(0),
            busy: b(&reload, "busy").unwrap_or(false),
            why: text(&reload, "why"),
        },
        ..TabSnapshot::default()
    };
    let cheats = a
        .get("cheats")
        .and_then(J::as_array)
        .into_iter()
        .flatten()
        .map(|c| CheatLine {
            name: text(c, "name"),
            folder: text(c, "folder"),
            note: text(c, "note"),
            kind: c.get("kind").and_then(J::as_u64).and_then(|k| u8::try_from(k).ok()).unwrap_or(1),
            on: b(c, "on").unwrap_or(false),
        })
        .collect();
    with(|t| {
        t.snap = Arc::new(snap);
        t.builder = b(a, "builder").unwrap_or(false);
        t.safe_start = a.get("safeStart").and_then(J::as_u64).and_then(|n| u8::try_from(n).ok()).unwrap_or(0);
        t.cheats = cheats;
    });
    Ok(J::Null)
}

/// What the mod asked of the tab, in order, since the last look.
#[must_use]
pub fn edits() -> J {
    json!(with(|t| std::mem::take(&mut t.edits)))
}
