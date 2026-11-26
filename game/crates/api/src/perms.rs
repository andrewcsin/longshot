//! Permissions (spec 12.4): what the player granted each mod, the game's own prompt that asks, the module
//! `longshot/permissions` (`has`, `request`, `changed`).
//!
//! What a mod holds is its manifest's permissions and optional permissions that the player granted, kept in
//! `profile.json` as the mod's `"granted"` list (the unsafe tier's in `trust.json`: the loader writes both). The
//! prompt asks, in the schema's words, when:
//!
//! - **Enable**: the player turns a script mod on in the Mods tab and has not granted everything its manifest requires
//!   (a yes grants them and turns it on);
//! - **Start**: a mod that is on waits at the start for permissions the player has not granted (a yes starts it);
//! - **Update**: the same for a mod that had a `"granted"` list (a new version that asks for more is asked about again);
//! - **Request**: a running mod asks for one of its optional permissions (`permissions.request`: a yes grants it at
//!   once).
//!
//! A `net:<origin>` permission is one per origin, kept normalized ([`permission::origin_name`]), at most [`ORIGINS`] a
//! mod. The prompt is drawn by the menu, above anything a mod can draw, and answered only by the player: the menu's
//! thread answers ([`Perms::answer`]); the main thread applies the answer at the next acquire phase
//! ([`Perms::frame`]), before the frame event, and `permissions.changed` fires after `update` and `settings.changed`.
//! What both threads share is under one lock.

use std::collections::{BTreeMap, BTreeSet};
use std::sync::{Arc, Mutex, MutexGuard};

use game_sites::MainThread;

use crate::call::Promise;
use crate::error::{ApiError, ApiResult};
use crate::manifest::{ModManifest, permission};
use crate::value::Value;

/// Mods whose grants are kept.
pub const MODS: usize = 256;
/// Prompts waiting at once, all mods together.
pub const PROMPTS: usize = 32;
/// Prompts one mod may have waiting (each merges what it asks again).
pub const PROMPTS_PER_MOD: usize = 4;
/// Requests of one permission by one mod answered by one prompt.
pub const PROMPT_PROMISES: usize = 8;
/// `net:<origin>` grants kept for one mod (the manifest's cap).
pub const ORIGINS: usize = 64;
/// Permission switches of the Mods tab waiting for the next frame.
pub const SWITCHES: usize = 64;

/// A set of granted permissions, by name: the schema's, and `net:<origin>`s normalized.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Grants {
    names: BTreeSet<String>,
}

impl Grants {
    /// The grants of these names (each origin normalized; one that is no origin of a mod's is left out).
    pub fn from_names<'a>(names: impl IntoIterator<Item = &'a str>) -> Self {
        let mut g = Grants::default();
        for n in names {
            g.insert(n);
        }
        g
    }

    fn key(name: &str) -> Option<String> {
        if permission::is_origin_permission(name) { permission::origin_name(name) } else { Some(name.to_owned()) }
    }

    /// Whether it holds `name` (an origin compared normalized: `net:wss://x.org:443` granted is `net:wss://x.org`; a
    /// hooks tier by itself or a tier above it, [`permission::held_by`]).
    #[must_use]
    pub fn has(&self, name: &str) -> bool {
        let tiers = permission::held_by(name);
        if !tiers.is_empty() {
            return tiers.iter().any(|t| self.names.contains(*t));
        }
        Self::key(name).is_some_and(|k| self.names.contains(&k))
    }

    /// Whether it may reach `origin_perm`: that origin, or `net:*`.
    #[must_use]
    pub fn reaches(&self, origin_perm: &str) -> bool {
        self.names.contains("net:*") || self.has(origin_perm)
    }

    /// `name` granted: `false` when it is no permission name (an origin not well formed).
    pub fn insert(&mut self, name: &str) -> bool {
        match Self::key(name) {
            Some(k) => {
                self.names.insert(k);
                true
            }
            None => false,
        }
    }

    /// `name` taken back.
    pub fn remove(&mut self, name: &str) {
        if let Some(k) = Self::key(name) {
            self.names.remove(&k);
        }
    }

    /// Only the grants `keep` takes.
    pub fn retain(&mut self, mut keep: impl FnMut(&str) -> bool) {
        self.names.retain(|n| keep(n));
    }

    /// Every name, in order.
    pub fn iter(&self) -> impl Iterator<Item = &str> {
        self.names.iter().map(String::as_str)
    }

    /// How many origins it holds.
    #[must_use]
    pub fn origins(&self) -> usize {
        self.names.iter().filter(|n| permission::is_origin_permission(n)).count()
    }

    /// Nothing granted.
    #[must_use]
    pub fn is_empty(&self) -> bool {
        self.names.is_empty()
    }
}

/// Why the prompt asks.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum PromptKind {
    /// The player turns the mod on.
    Enable,
    /// The mod waits at the start.
    Start,
    /// A new version asks for more.
    Update,
    /// The running mod asks for an optional permission.
    Request,
}

struct Prompt {
    kind: PromptKind,
    serial: u32,
    id: String,
    /// The names asked for (origins normalized).
    ask: BTreeSet<String>,
    promises: Vec<Promise>,
    answer: Option<bool>,
}

#[derive(Default)]
struct ModGrants {
    granted: Grants,
    /// Asked for at run time in this session and turned down: not asked again.
    declined: BTreeSet<String>,
    /// The names of its `"granted"` list this Longshot does not know, as their JSON text: kept as they are.
    unknown: Vec<String>,
}

#[derive(Default)]
struct Inner {
    mods: BTreeMap<String, ModGrants>,
    prompts: Vec<Prompt>,
    serial: u32,
    /// The Mods tab's switches and answers, for the main thread: (mod, name, on).
    switches: Vec<(String, String, bool)>,
}

impl Inner {
    fn grants_of(&mut self, id: &str) -> Option<&mut ModGrants> {
        if !self.mods.contains_key(id) && self.mods.len() >= MODS {
            return None;
        }
        Some(self.mods.entry(id.to_owned()).or_default())
    }

    /// The mod's `"granted"` list as `profile.json` keeps it: every permission it holds (origins among them), then the
    /// names kept as they were.
    fn granted_json(&self, id: &str) -> String {
        let Some(g) = self.mods.get(id) else { return "[]".into() };
        let mut parts: Vec<String> = g.granted.iter().map(crate::json::string).collect();
        parts.extend(g.unknown.iter().cloned());
        format!("[{}]", parts.join(","))
    }

    /// A prompt queued, or merged into one that waits for the same mod and kind: `false` when the queue is full.
    fn queue(
        &mut self,
        kind: PromptKind,
        id: &str,
        ask: BTreeSet<String>,
        promise: Option<Promise>,
    ) -> Result<(), Option<Promise>> {
        let mine = self.prompts.iter().filter(|p| p.answer.is_none() && p.id == id).count();
        if let Some(p) = self.prompts.iter_mut().find(|p| {
            p.answer.is_none() && p.kind == kind && p.id == id && (kind != PromptKind::Request || p.ask == ask)
        }) {
            if promise.is_some() && p.promises.len() >= PROMPT_PROMISES {
                return Err(promise);
            }
            p.ask.extend(ask);
            p.promises.extend(promise);
            return Ok(());
        }
        if self.prompts.len() >= PROMPTS || mine >= PROMPTS_PER_MOD {
            return Err(promise);
        }
        self.serial = self.serial.wrapping_add(1).max(1);
        self.prompts.push(Prompt {
            kind,
            serial: self.serial,
            id: id.to_owned(),
            ask,
            promises: promise.into_iter().collect(),
            answer: None,
        });
        Ok(())
    }
}

/// One permission asked for, as the prompt shows it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Asked {
    /// Its name (an origin's normalized).
    pub name: String,
    /// What the player is told it does.
    pub told: &'static str,
    /// Its risk's name (`"low"`, `"medium"`, `"high"`, `"unsafe"`).
    pub risk: &'static str,
    /// What it names, shown under it ([`named`]: `settings.read`'s settings).
    pub names: Vec<String>,
}

/// What a permission of `m` names, for its prompt and its page: the other mods' settings `settings.read` reads (its
/// `"reads"`); nothing for the others.
#[must_use]
pub fn named(m: Option<&ModManifest>, permission: &str) -> Vec<String> {
    match m {
        Some(m) if permission == "settings.read" => m.reads.clone(),
        _ => Vec::new(),
    }
}

/// The prompt waiting, as the menu draws it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PromptView {
    /// Its number: the answer names it.
    pub serial: u32,
    /// Why it asks.
    pub kind: PromptKind,
    /// The mod's id.
    pub mod_id: String,
    /// The mod's name.
    pub mod_name: String,
    /// The mod's version.
    pub version: String,
    /// What it asks for.
    pub asked: Vec<Asked>,
}

/// One permission of a mod's page.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PermissionRow {
    /// Its name, as the manifest has it.
    pub name: String,
    /// An optional one (the player may switch it).
    pub optional: bool,
    /// What it does, in the schema's words.
    pub told: &'static str,
    /// Its risk's name.
    pub risk: &'static str,
    /// Granted now.
    pub granted: bool,
    /// The player may switch it (optional, and not a system mod's).
    pub switchable: bool,
    /// What it names ([`named`]).
    pub names: Vec<String>,
}

/// What [`Perms::frame`] hands the loader: grants to write, mods to turn on, mods that may start now.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct PermsFrame {
    /// Each mod whose grants changed, with its `"granted"` list's JSON (written to `profile.json` and the trust file).
    pub saves: Vec<(String, String)>,
    /// Mods whose switch-on prompt the player allowed: turned on.
    pub enable: Vec<String>,
    /// Mods that waited for these grants: prepared again.
    pub granted: Vec<String>,
}

/// The permissions service.
#[derive(Default)]
pub struct Perms {
    shared: Arc<Mutex<Inner>>,
    /// Each running mod's grants (main thread).
    running: BTreeMap<String, Grants>,
    /// `permissions.changed` to fire: (mod, permission, granted).
    changed: Vec<(String, String, bool)>,
    /// The Mods tab draws the prompt (`Hosts::drawn`): without it nothing is asked, and a mod is told where to grant.
    prompts_drawn: bool,
}

/// A permission's risk as its word, as the Mods tab and the launchers show it ("low" ...).
#[must_use]
pub fn risk_name(i: &permission::Info) -> &'static str {
    use crate::bindings::Risk;
    match i.risk {
        Risk::Low => "low",
        Risk::Medium => "medium",
        Risk::High => "high",
        Risk::Unsafe => "unsafe",
    }
}

impl Perms {
    /// An empty service.
    #[must_use]
    pub fn new() -> Self {
        Self::default()
    }

    fn lock(&self) -> MutexGuard<'_, Inner> {
        self.shared.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
    }

    /// Whether the Mods tab draws the prompt and the player can answer it ([`crate::services::host::Drawn`]).
    pub fn set_prompts_drawn(&mut self, drawn: bool) {
        self.prompts_drawn = drawn;
    }

    /// Whether a mod can be asked for a permission: the Mods tab draws the prompt.
    #[must_use]
    pub fn prompts_drawn(&self) -> bool {
        self.prompts_drawn
    }

    /// A handle for the menu's thread (the prompt and its answer).
    #[must_use]
    pub fn menu(&self) -> PermsMenu {
        PermsMenu { shared: Arc::clone(&self.shared) }
    }

    /// What `profile.json` grants a mod (its `"granted"` list's JSON, `None` none): its grants are these now, not added to
    /// the last. A system mod's are its manifest's (the loader gives them).
    pub fn listed(&mut self, id: &str, json: Option<&str>, _system: bool) {
        let mut granted = Grants::default();
        let mut unknown = Vec::new();
        let mut origins = 0;
        if let Some(Ok(v)) = json.map(|j| crate::json::parse(j, crate::json::Rules::LIST))
            && let crate::json::Kind::Array(items) = &v.kind
        {
            for e in items {
                let Some(name) = e.as_str() else { continue };
                if let Some(norm) = permission::origin_name(name) {
                    // (an origin's grant: kept normalized, at most ORIGINS)
                    if origins >= ORIGINS {
                        host_sys::log::warn(&format!(
                            "mods: {id}: profile.json grants more than {ORIGINS} origins: {norm} is left out"
                        ));
                        continue;
                    }
                    origins += 1;
                    granted.insert(&norm);
                } else if permission::info(name).is_some() {
                    granted.insert(name);
                } else if name != permission::NET_ORIGIN {
                    // (a newer launcher's: kept as the file has it)
                    unknown.push(e.raw(json.unwrap_or_default()).to_owned());
                }
            }
        }
        let mut inner = self.lock();
        if let Some(g) = inner.grants_of(id) {
            g.granted = granted;
            g.unknown = unknown;
        }
    }

    /// What the player granted a mod now (`profile.json`'s, and every answer and switch since).
    #[must_use]
    pub fn granted(&self, id: &str) -> Grants {
        self.lock().mods.get(id).map(|g| g.granted.clone()).unwrap_or_default()
    }

    /// The prompt asks for what a mod that waits at the start lacks (`update`: it had a `"granted"` list).
    pub fn prompt_start(&mut self, m: &ModManifest, missing: Vec<String>, update: bool) {
        if !self.prompts_drawn {
            host_sys::log::warn(&format!(
                "mods: {}: it waits for permissions, and this Longshot cannot ask for them: grant them in profile.json",
                m.id
            ));
            return;
        }
        let ask: BTreeSet<String> = missing.iter().filter_map(|n| Grants::key(n)).collect();
        let kind = if update { PromptKind::Update } else { PromptKind::Start };
        let queued = self.lock().queue(kind, &m.id, ask, None).is_ok();
        if queued {
            host_sys::log::info(&format!("mods: {}: the game asks the player for the permissions it waits for", m.id));
        } else {
            host_sys::log::warn(&format!(
                "mods: {}: too many permission prompts wait: the game does not ask now (turn the mod off and on in the Mods tab to be asked)",
                m.id
            ));
        }
    }

    /// The prompt asks before a script mod is turned on, when it lacks what its manifest requires: `true` when it asks
    /// (the switch waits for the answer).
    pub fn prompt_enable(&mut self, m: &ModManifest) -> bool {
        if m.runtime.is_none() || !self.prompts_drawn {
            return false;
        }
        let have = self.granted(&m.id);
        let ask: BTreeSet<String> = m
            .permissions
            .iter()
            .filter(|p| permission::info(p).is_some() && !have.has(p))
            .filter_map(|p| Grants::key(p))
            .collect();
        !ask.is_empty() && self.lock().queue(PromptKind::Enable, &m.id, ask, None).is_ok()
    }

    /// A mod taken off by the switches: its prompts (but a running one's requests) withdrawn.
    pub fn withdraw(&mut self, id: &str) {
        self.lock().prompts.retain(|p| p.answer.is_some() || p.kind == PromptKind::Request || p.id != id);
    }

    /// A mod started with these grants.
    pub fn started(&mut self, id: &str, grants: Grants) {
        self.running.insert(id.to_owned(), grants);
    }

    /// A running mod's grants now (none when it does not run).
    #[must_use]
    pub fn running_grants(&self, id: &str) -> Grants {
        self.running.get(id).cloned().unwrap_or_default()
    }

    /// A mod stopped: its grants and its requests waiting go.
    pub fn gone(&mut self, id: &str) {
        self.running.remove(id);
        self.lock().prompts.retain(|p| !(p.kind == PromptKind::Request && p.id == id));
    }

    /// `permissions.has`: whether the running mod holds `permission` now (an origin by `net:*` too).
    #[must_use]
    pub fn has(&self, id: &str, permission: &str) -> bool {
        let g = self.running.get(id);
        if permission::is_origin_permission(permission) {
            return permission::origin_name(permission).is_some() && g.is_some_and(|g| g.reaches(permission));
        }
        permission::info(permission).is_some() && g.is_some_and(|g| g.has(permission))
    }

    /// `permissions.request`: the running mod asks for one of its manifest's permissions; the promise settles with
    /// whether it holds it once the player answered (at once when it holds it already, or the player turned it down
    /// this session, or it is one this Longshot does not have).
    pub fn request(
        &mut self,
        _main: &MainThread,
        id: &str,
        m: &ModManifest,
        name: &str,
        promise: Promise,
    ) -> ApiResult<()> {
        let optional = m.optional_permissions.iter().any(|p| p == name);
        if !optional && !m.permissions.iter().any(|p| p == name) {
            let shown: String = name.chars().take(64).collect();
            return Err(ApiError::argument(format!(
                "\"{shown}\" is not one of mod.json's optionalPermissions: a mod asks only for what its manifest names"
            )));
        }
        let origin = permission::origin_name(name);
        if permission::info(name).is_none() || (permission::is_origin_permission(name) && origin.is_none()) {
            promise.resolve(Value::Bool(false)); // (one this Longshot does not have: never granted here)
            return Ok(());
        }
        let holds =
            if origin.is_some() { self.running.get(id).is_some_and(|g| g.has(name)) } else { self.has(id, name) };
        if holds {
            promise.resolve(Value::Bool(true));
            return Ok(());
        }
        if origin.is_some() && !optional {
            promise.resolve(Value::Bool(false)); // (a required origin it lacks: asked for at the start)
            return Ok(());
        }
        if !self.prompts_drawn {
            // (permissions.request is absent then, so its thunk throws first; a caller past it is told no)
            promise.resolve(Value::Bool(false));
            return Ok(());
        }
        let key = origin.unwrap_or_else(|| name.to_owned());
        let mut inner = self.lock();
        if inner.mods.get(id).is_some_and(|g| g.declined.contains(&key)) {
            drop(inner);
            promise.resolve(Value::Bool(false));
            return Ok(());
        }
        let queued = inner.queue(PromptKind::Request, id, BTreeSet::from([key.clone()]), Some(promise));
        drop(inner);
        match queued {
            Ok(()) => {
                host_sys::log::info(&format!("script runtime: {id} asks the player for {key}"));
                Ok(())
            }
            Err(promise) => {
                // (the promise is not the API's to keep: the call throws)
                drop(promise);
                Err(ApiError::limit(format!(
                    "too many permission requests wait for the player ({PROMPTS_PER_MOD} at most for a mod, {PROMPTS} for all of them)"
                )))
            }
        }
    }

    /// The Mods tab's switch of an optional permission on a mod's page: the `"granted"` list to write when it changed
    /// (a system mod's are its manifest's: no switch).
    pub fn switch(&mut self, id: &str, name: &str, on: bool, system: bool) -> Option<String> {
        if system || permission::info(name).is_none() || name == permission::NET_ORIGIN {
            return None;
        }
        let mut inner = self.lock();
        let had = inner.mods.get(id).is_some_and(|g| g.granted.has(name));
        if had == on {
            return None;
        }
        let g = inner.grants_of(id)?;
        if on {
            if permission::is_origin_permission(name) && g.granted.origins() >= ORIGINS {
                host_sys::log::warn(&format!("mods: {id}: more than {ORIGINS} origins granted: {name} is not kept"));
                return None;
            }
            g.granted.insert(name);
            if let Some(k) = Grants::key(name) {
                g.declined.remove(&k);
            }
        } else {
            g.granted.remove(name);
        }
        let queued = inner.switches.len() < SWITCHES;
        if queued {
            inner.switches.push((id.to_owned(), name.to_owned(), on));
        }
        let json = inner.granted_json(id);
        drop(inner);
        host_sys::log::info(&format!(
            "mods: {id}: the player {} {name}{}",
            if on { "granted" } else { "took back" },
            if queued { "" } else { " (applied at the next start)" }
        ));
        Some(json)
    }

    /// The menu's answer to the prompt (the menu's thread may call it through [`PermsMenu::answer`]).
    pub fn answer(&self, serial: u32, allow: bool) {
        self.menu().answer(serial, allow);
    }

    /// The prompt waiting, the first, for the menu (`manifest`: a mod's, for its name and version).
    #[must_use]
    pub fn prompt_view(&self, manifest: impl Fn(&str) -> Option<Arc<ModManifest>>) -> Option<PromptView> {
        let (serial, kind, id, ask) = {
            let inner = self.lock();
            let p = inner.prompts.iter().find(|p| p.answer.is_none())?;
            (p.serial, p.kind, p.id.clone(), p.ask.clone())
        };
        let m = manifest(&id);
        let asked = ask
            .iter()
            .filter_map(|n| {
                permission::info(n).map(|i| Asked {
                    name: n.clone(),
                    told: i.told,
                    risk: risk_name(&i),
                    names: named(m.as_deref(), n),
                })
            })
            .collect();
        Some(PromptView {
            serial,
            kind,
            mod_name: m.as_ref().map_or_else(|| id.clone(), |m| m.name.clone()),
            version: m.as_ref().map(|m| m.version.to_string()).unwrap_or_default(),
            mod_id: id,
            asked,
        })
    }

    /// A mod's permissions as its page lists them: the required, then the optional.
    #[must_use]
    pub fn rows(&self, id: &str, m: &ModManifest, system: bool) -> Vec<PermissionRow> {
        let have = self.granted(id);
        m.all_permissions()
            .map(|(name, optional)| {
                let info = permission::info(name);
                PermissionRow {
                    name: name.to_owned(),
                    optional,
                    told: info.map_or("", |i| i.told),
                    risk: info.as_ref().map_or("high", risk_name),
                    granted: system || (info.is_some() && have.has(name)),
                    switchable: optional && !system,
                    names: named(Some(m), name),
                }
            })
            .collect()
    }

    /// At the acquire phase, before the frame event: the player's answers and the page's switches applied to the
    /// running mods (a request's promise settled), and what the loader is to do of them.
    pub fn frame(&mut self, _main: &MainThread) -> PermsFrame {
        let (done, switches) = {
            let mut inner = self.lock();
            let mut done = Vec::new();
            let mut i = 0;
            while i < inner.prompts.len() {
                if inner.prompts[i].answer.is_some() {
                    done.push(inner.prompts.remove(i));
                } else {
                    i += 1;
                }
            }
            (done, std::mem::take(&mut inner.switches))
        };
        let mut out = PermsFrame::default();
        for p in done {
            let allow = p.answer == Some(true);
            let mut inner = self.lock();
            if let Some(g) = inner.grants_of(&p.id) {
                if allow {
                    for n in &p.ask {
                        if permission::is_origin_permission(n) && g.granted.origins() >= ORIGINS {
                            host_sys::log::warn(&format!(
                                "mods: {}: more than {ORIGINS} origins granted: the rest are not kept",
                                p.id
                            ));
                            continue;
                        }
                        g.granted.insert(n);
                    }
                } else if p.kind == PromptKind::Request {
                    g.declined.extend(p.ask.iter().cloned());
                }
            }
            if allow {
                out.saves.push((p.id.clone(), inner.granted_json(&p.id)));
            }
            drop(inner);
            host_sys::log::info(&format!(
                "mods: {}: the player {} the permissions it asked for",
                p.id,
                if allow { "granted" } else { "did not grant" }
            ));
            match p.kind {
                PromptKind::Start | PromptKind::Update | PromptKind::Enable => {
                    if allow {
                        out.granted.push(p.id.clone());
                        if p.kind == PromptKind::Enable {
                            out.enable.push(p.id.clone());
                        }
                    }
                }
                PromptKind::Request => {
                    let given = allow && self.running.contains_key(&p.id);
                    if given {
                        let g = self.running.get_mut(&p.id).expect("running");
                        for n in &p.ask {
                            if !g.has(n) {
                                g.insert(n);
                                self.changed.push((p.id.clone(), n.clone(), true));
                            }
                        }
                    }
                    for promise in p.promises {
                        promise.resolve(Value::Bool(given));
                    }
                }
            }
        }
        for (id, name, on) in switches {
            let Some(g) = self.running.get_mut(&id) else { continue };
            if g.has(&name) == on {
                continue;
            }
            if on {
                g.insert(&name);
            } else {
                g.remove(&name);
            }
            self.changed.push((id, Grants::key(&name).unwrap_or(name), on));
        }
        out
    }

    /// `permissions.changed`, each running mod's own, after `update` and `settings.changed`: (mod, its payload).
    pub fn fire(&mut self, _main: &MainThread) -> Vec<(String, Value)> {
        std::mem::take(&mut self.changed)
            .into_iter()
            .filter(|(id, _, _)| self.running.contains_key(id))
            .map(|(id, name, on)| {
                (
                    id,
                    Value::Record(vec![
                        ("permission".into(), Value::String(name)),
                        ("granted".into(), Value::Bool(on)),
                    ]),
                )
            })
            .collect()
    }
}

/// The permissions as the menu's thread reaches them: the prompt, and its answer.
#[derive(Clone)]
pub struct PermsMenu {
    shared: Arc<Mutex<Inner>>,
}

impl PermsMenu {
    /// The serial of the prompt waiting, 0 none.
    #[must_use]
    pub fn waiting(&self) -> u32 {
        self.shared
            .lock()
            .unwrap_or_else(std::sync::PoisonError::into_inner)
            .prompts
            .iter()
            .find(|p| p.answer.is_none())
            .map_or(0, |p| p.serial)
    }

    /// The player's answer to the prompt drawn (`serial`: the one it was; a prompt that went before the answer is not
    /// this one's). Applied at the main thread's next acquire phase, which also writes the grants (never this thread:
    /// the C wrote `profile.json` from the menu's thread, racing the main thread's own writes of it).
    pub fn answer(&self, serial: u32, allow: bool) {
        let mut inner = self.shared.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
        let Some(i) = inner.prompts.iter().position(|p| p.answer.is_none()) else { return };
        if inner.prompts[i].serial != serial {
            return;
        }
        // (Not now on a switch-on prompt leaves nothing to do)
        if inner.prompts[i].kind == PromptKind::Enable && !allow {
            inner.prompts.remove(i);
            return;
        }
        inner.prompts[i].answer = Some(allow);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::call::{Settled, Settlements};
    use crate::manifest::{Reader, parse};

    #[test]
    fn a_hooks_tier_holds_the_ones_below_it() {
        let g = Grants::from_names(["hooks.change"]);
        assert!(g.has("hooks.observe") && g.has("hooks.change"));
        assert!(!g.has("hooks.unsafe"), "change does not hold unsafe");
        let g = Grants::from_names(["hooks.unsafe"]);
        assert!(g.has("hooks.observe") && g.has("hooks.change") && g.has("hooks.unsafe"));
        let g = Grants::from_names(["hooks.observe"]);
        assert!(!g.has("hooks.change") && !g.has("state.read"));
    }

    fn man(perms: &str, optional: &str) -> ModManifest {
        let t = format!(
            "{{\"id\":\"a/b\",\"name\":\"B\",\"version\":\"1.0.0\",\"api\":\"0.3\",\"runtime\":\"js\",\"entry\":\"m.js\",\
             \"permissions\":[{perms}],\"optionalPermissions\":[{optional}]}}"
        );
        parse(t.as_bytes(), Reader::Player).unwrap()
    }

    #[test]
    fn listed_grants_keep_unknown_names_and_normalize_origins() {
        let mut p = Perms::new();
        p.listed("a/b", Some("[\"storage\",\"net:wss://X.org:443\",\"later.thing\"]"), false);
        let g = p.granted("a/b");
        assert!(g.has("storage") && g.has("net:wss://x.org"));
        assert_eq!(p.lock().granted_json("a/b"), "[\"net:wss://x.org\",\"storage\",\"later.thing\"]");
    }

    /// The service as it is with the Mods tab drawing the prompt.
    fn prompting() -> Perms {
        let mut p = Perms::new();
        p.set_prompts_drawn(true);
        p
    }

    #[test]
    fn with_no_prompt_drawn_a_request_is_told_no_at_once() {
        let main = MainThread::for_tests();
        let m = man("", "\"ui.hud\"");
        let mut p = Perms::new();
        p.started("a/b", Grants::default());
        let settled = Arc::new(Settlements::default());
        p.request(&main, "a/b", &m, "ui.hud", settled.promise(1)).unwrap();
        assert!(p.prompt_view(|_| None).is_none(), "nothing asked");
        assert_eq!(settled.take(&main), [(1, Settled::Whole(Ok(Value::Bool(false))))]);
    }

    #[test]
    fn a_request_is_answered_at_the_next_frame() {
        let main = MainThread::for_tests();
        let m = man("", "\"ui.hud\"");
        let mut p = prompting();
        p.started("a/b", Grants::default());
        let settled = Arc::new(Settlements::default());
        p.request(&main, "a/b", &m, "ui.hud", settled.promise(1)).unwrap();
        let view = p.prompt_view(|_| None).unwrap();
        assert_eq!(view.kind, PromptKind::Request);
        p.menu().answer(view.serial, true);
        let f = p.frame(&main);
        assert_eq!(f.saves, [("a/b".to_owned(), "[\"ui.hud\"]".to_owned())]);
        assert_eq!(settled.take(&main), [(1, Settled::Whole(Ok(Value::Bool(true))))]);
        assert!(p.has("a/b", "ui.hud"));
        assert_eq!(p.fire(&main).len(), 1);
        assert!(p.request(&main, "a/b", &m, "state.write", settled.promise(2)).is_err(), "not in the manifest");
    }

    #[test]
    fn a_declined_request_is_not_asked_again() {
        let main = MainThread::for_tests();
        let m = man("", "\"ui.hud\"");
        let mut p = prompting();
        p.started("a/b", Grants::default());
        let settled = Arc::new(Settlements::default());
        p.request(&main, "a/b", &m, "ui.hud", settled.promise(1)).unwrap();
        let s = p.menu().waiting();
        p.menu().answer(s, false);
        p.frame(&main);
        p.request(&main, "a/b", &m, "ui.hud", settled.promise(2)).unwrap();
        assert_eq!(p.menu().waiting(), 0);
        assert_eq!(
            settled.take(&main),
            [(1, Settled::Whole(Ok(Value::Bool(false)))), (2, Settled::Whole(Ok(Value::Bool(false))))]
        );
    }

    #[test]
    fn prompts_are_capped_per_mod() {
        let p = Perms::new();
        for i in 0..=PROMPTS_PER_MOD {
            let ask = BTreeSet::from([format!("p{i}")]);
            let r = p.lock().queue(PromptKind::Request, "a/b", ask, None);
            assert_eq!(r.is_ok(), i < PROMPTS_PER_MOD, "{i}");
        }
        assert!(
            p.lock().queue(PromptKind::Request, "a/b", BTreeSet::from(["p0".to_owned()]), None).is_ok(),
            "the same ask merges"
        );
    }

    #[test]
    fn the_page_switch_reaches_the_running_mod() {
        let main = MainThread::for_tests();
        let mut p = Perms::new();
        p.started("a/b", Grants::default());
        assert!(p.switch("a/b", "ui.hud", true, false).is_some());
        assert!(p.switch("a/b", "ui.hud", true, false).is_none(), "no change");
        p.frame(&main);
        assert!(p.has("a/b", "ui.hud"));
        assert!(p.switch("system/x", "ui.hud", true, true).is_none(), "a system mod's are its manifest's");
    }
}
