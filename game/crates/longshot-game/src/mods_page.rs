//! The Insert menu's Mods tab through `game.h` (game/DESIGN.md, "Still to port" 9): the loader's rows
//! (`api::loader::tab`), one snapshot at a time, turned into the C block the renderer reads (`game_mods_snapshot`), and
//! the menu's edits queued back to the loader by id (`game_mod_edit`, `game_mod_setting_set`,
//! `game_mod_permission_set`, `game_mod_prompt_answer`), made at the next acquire phase.
//!
//! The structs are the mod API branch's `MkwVkMod*` of `gpu/vk/modpage.h`, field for field, under the game side's
//! names. A block owns every string and array it points to; the newest two are kept, so a pointer the renderer holds
//! stays valid until the next call (the contract), and one call later still.

use core::ffi::{CStr, c_char, c_int};
use std::collections::BTreeMap;
use std::ffi::CString;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use api::loader::{Edit, PageStatus, TabHandle, TabRow, TabSnapshot};
use api::manifest::{SettingScope, SettingType};
use api::perms::{PermissionRow, PromptKind, PromptView};
use api::services::shared::{ArgKind, CommandArg, HudPlace, REGION_NAMES, SharedView};
use api::settings::SettingRow;
use api::settings::service::DEBUG_KEY;

/// `GameModPage.status`: the page's status (`GAME_MOD_*`, in [`PageStatus`]'s order).
fn status_of(s: PageStatus) -> c_int {
    match s {
        PageStatus::Off => 0,
        PageStatus::Starting => 1,
        PageStatus::Running => 2,
        PageStatus::Waiting => 3,
        PageStatus::Stopped => 4,
        PageStatus::Failed => 5,
        PageStatus::NotLoaded => 6,
        PageStatus::Cannot => 7,
        PageStatus::Files => 8,
    }
}

/// `GAME_PROMPT_*`.
fn prompt_kind(k: PromptKind) -> c_int {
    match k {
        PromptKind::Enable => 0,
        PromptKind::Start => 1,
        PromptKind::Update => 2,
        PromptKind::Request => 3,
    }
}

/// A risk's name as `GameModPermission.risk`: 0 low, 1 medium, 2 high, 3 unsafe.
fn risk_of(name: &str) -> c_int {
    match name {
        "medium" => 1,
        "high" => 2,
        "unsafe" => 3,
        _ => 0,
    }
}

/// `game.h`'s `GameModSetting`: one row of a mod's page (C's `type` is `kind` here).
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModSetting {
    /// Its id (what `game_mod_setting_set` names), its label and its help (`""` none).
    pub id: *const c_char,
    /// Its label.
    pub label: *const c_char,
    /// Its help, `""` for none.
    pub help: *const c_char,
    /// `GAME_MOD_SETTING_*`.
    pub kind: c_int,
    /// `GAME_MOD_SCOPE_*`.
    pub scope: c_int,
    /// A change takes effect at the next start.
    pub restart: c_int,
    /// A secret text: shown as dots.
    pub secret: c_int,
    /// The player may change it now.
    pub editable: c_int,
    /// A choice's options: how many.
    pub noptions: c_int,
    /// A choice's options' labels.
    pub options: *const *const c_char,
    /// A slider's or a number's lowest.
    pub min: f64,
    /// Its highest.
    pub max: f64,
    /// Its step (0: any).
    pub step: f64,
    /// It has a lowest.
    pub has_min: c_int,
    /// It has a highest.
    pub has_max: c_int,
    /// A slider's or a number's unit, `""` none.
    pub unit: *const c_char,
    /// A text's most bytes.
    pub max_length: c_int,
    /// A toggle's value.
    pub on: c_int,
    /// A slider's or a number's value, a choice's index.
    pub number: f64,
    /// A text's or a colour's value (`""` for the others).
    pub text: *const c_char,
    /// A keybind's key, `""` none.
    pub key: *const c_char,
    /// A keybind's controller button, `""` none.
    pub pad: *const c_char,
    /// Nothing valid is stored: its default.
    pub is_default: c_int,
}

/// `game.h`'s `GameModPermission`.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModPermission {
    /// Its name, as the manifest names it.
    pub name: *const c_char,
    /// What the player is told it does.
    pub told: *const c_char,
    /// 0 low, 1 medium, 2 high, 3 unsafe.
    pub risk: c_int,
    /// An optional one (the player may switch it).
    pub optional: c_int,
    /// Granted now.
    pub granted: c_int,
}

/// `game.h`'s `GameModPage`: a manifest mod's page.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModPage {
    /// Its id.
    pub id: *const c_char,
    /// Its name.
    pub name: *const c_char,
    /// Its version.
    pub version: *const c_char,
    /// Who made it (`""` none).
    pub author: *const c_char,
    /// What its state says.
    pub state: *const c_char,
    /// It runs now.
    pub running: c_int,
    /// How many settings' rows its page has.
    pub settings: c_int,
    /// How many permissions' rows its page has.
    pub permissions: c_int,
    /// Its last frame's time, ms (0: not measured here).
    pub frame_ms: f64,
    /// Its frames' average time, ms (0: not measured here).
    pub frame_avg_ms: f64,
    /// `GAME_MOD_*`.
    pub status: c_int,
    /// Its switch takes effect while the game runs.
    pub live: c_int,
    /// Its page offers Start again.
    pub can_restart: c_int,
}

/// `game.h`'s `GameModPrompt`: the permission prompt waiting.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModPrompt {
    /// The mod's id.
    pub mod_id: *const c_char,
    /// The mod's name.
    pub mod_name: *const c_char,
    /// The mod's version.
    pub version: *const c_char,
    /// `GAME_PROMPT_*`.
    pub kind: c_int,
    /// How many permissions it asks for.
    pub count: c_int,
    /// Their names.
    pub names: *const *const c_char,
    /// What the player is told of each.
    pub told: *const *const c_char,
    /// Each one's risk (as `GameModPermission.risk`).
    pub risks: *const c_int,
    /// Its number: the answer names it (never 0).
    pub serial: u32,
}

/// `game.h`'s `GameModRow`: one row of the Mods tab.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModRow {
    /// Its id: what an edit names it by.
    pub id: *const c_char,
    /// What it is.
    pub detail: *const c_char,
    /// What keeps it off or what it does.
    pub note: *const c_char,
    /// Its switch.
    pub enabled: c_int,
    /// Its switch takes effect while the game runs.
    pub live: c_int,
    /// A system mod (first, never moved).
    pub system: c_int,
    /// The player cannot switch it off.
    pub required: c_int,
    /// Its code waits for the player's acceptance of `warning` (edit op 4).
    pub asks: c_int,
    /// What the player is told before accepting it (`""` when it asks nothing).
    pub warning: *const c_char,
    /// It waits for a build (its sites, its ExeFS patches).
    pub build: c_int,
    /// The running mods that need it: how many.
    pub ndependents: c_int,
    /// Their names (asked before it goes off).
    pub dependents: *const *const c_char,
    /// It has a page (a manifest mod).
    pub has_page: c_int,
    /// Its page.
    pub page: GameModPage,
    /// Its page's settings: how many.
    pub nsettings: c_int,
    /// Its page's settings.
    pub settings: *const GameModSetting,
    /// It has an "Open debug page" row (key `$debugKey`).
    pub has_debug_key: c_int,
    /// That row.
    pub debug_key: GameModSetting,
    /// Its permissions: how many.
    pub npermissions: c_int,
    /// Its permissions, required then optional.
    pub permissions: *const GameModPermission,
    /// The name of its folder when it brings cheats (`hos_cheat_info`'s mod: its page lists them), `""` none.
    pub cheats_folder: *const c_char,
    /// What the build did with its code modules (its page's Code modules line), `""` none.
    pub modules: *const c_char,
    /// What its last stop undid of its writes, while it is off or stopped (its page's Changes line), `""` none.
    pub changes: *const c_char,
}

/// `game.h`'s `GameModKeybind`: one binding of the Keybinds page.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModKeybind {
    /// The mod's id.
    pub mod_id: *const c_char,
    /// Its keybind setting's id (`setting`), or its registry entry's.
    pub action: *const c_char,
    /// What it does.
    pub label: *const c_char,
    /// The key, `""` none.
    pub key: *const c_char,
    /// The controller's button or chord, `""` none.
    pub pad: *const c_char,
    /// A keybind setting: rebound by `game_mod_setting_set(mod_id, action, ...)`.
    pub setting: c_int,
    /// The bindings it clashes with: how many.
    pub nclashes: c_int,
    /// Their places in the list.
    pub clashes: *const c_int,
}

/// `game.h`'s `GameModCommandArg`.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModCommandArg {
    /// Its name (the key of the arguments' object).
    pub name: *const c_char,
    /// What the palette calls it.
    pub label: *const c_char,
    /// `GAME_ARG_*`: 0 toggle, 1 choice, 2 number, 3 text.
    pub kind: c_int,
    /// A choice's options: how many.
    pub noptions: c_int,
    /// Its options.
    pub options: *const *const c_char,
    /// A number's lowest, highest and step (0 any).
    pub min: f64,
    /// Likewise.
    pub max: f64,
    /// Likewise.
    pub step: f64,
    /// Its default: a toggle's on, a number, a choice's index (in `number`), a text's.
    pub on: c_int,
    /// Likewise.
    pub number: f64,
    /// Likewise.
    pub text: *const c_char,
}

/// `game.h`'s `GameModCommand`: one command of the palette.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModCommand {
    /// The mod's id.
    pub mod_id: *const c_char,
    /// Its id.
    pub id: *const c_char,
    /// What the palette calls it.
    pub label: *const c_char,
    /// More about it, `""` none.
    pub help: *const c_char,
    /// Its arguments: how many.
    pub nargs: c_int,
    /// Its arguments.
    pub args: *const GameModCommandArg,
}

/// `game.h`'s `GameModHudRoot`: one of a mod's HUD roots on the HUD page.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModHudRoot {
    /// The mod's id.
    pub mod_id: *const c_char,
    /// Its key among the mod's roots (what the edit names).
    pub key: *const c_char,
    /// What the page calls it.
    pub label: *const c_char,
    /// The mod's own region (`MKWVK_UI_REGION_*`).
    pub region: c_int,
    /// The region the player moved it to, -1 none.
    pub moved_to: c_int,
    /// The player hid it.
    pub hidden: c_int,
}

/// `game.h`'s `GameModsSnapshot`: the tab whole.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct GameModsSnapshot {
    /// One more each one built.
    pub serial: u64,
    /// The menu's edits taken when it was built.
    pub edits: u64,
    /// 0, or a number for the order and switches (restart to apply).
    pub changed: u64,
    /// `profile.json` is not a list.
    pub list_bad: c_int,
    /// The last change could not be written.
    pub unsaved: c_int,
    /// How many rows.
    pub count: c_int,
    /// The rows, in the list's order, system mods first.
    pub rows: *const GameModRow,
    /// A permission prompt waits.
    pub has_prompt: c_int,
    /// That prompt, drawn above everything.
    pub prompt: GameModPrompt,
    /// The Keybinds page: how many bindings.
    pub nkeybinds: c_int,
    /// The bindings, in load order, with their clashes.
    pub keybinds: *const GameModKeybind,
    /// The Commands page (the palette): how many commands.
    pub ncommands: c_int,
    /// The commands, in load order.
    pub commands: *const GameModCommand,
    /// The HUD page: how many roots.
    pub nhud: c_int,
    /// The mods' HUD roots, in load order.
    pub hud: *const GameModHudRoot,
    /// Entries of Longshot's registries left out as malformed.
    pub shared_refused: c_int,
    /// Changed paths the map loaded, offering its reload (the list's first line); 0 none.
    pub reload_paths: u32,
    /// A reload of the map is under way.
    pub reload_busy: c_int,
    /// The last reload's failure, `""` none.
    pub reload_why: *const c_char,
    /// This start is a Safe start, no mods but Longshot's `always` ones: 0 not, 1 set for the game (`HOS_NO_MODS`, a
    /// restart keeps it), 2 the tab's, asked for this start alone ([`crate::safe_start`]).
    pub safe_start: c_int,
    /// How many mods on have code that waits for a build: a restart goes through the builder.
    pub nrebuild: c_int,
    /// The game holds a channel to the builder that started it (`crate::builder_link`): a restart can build it, and
    /// mods can be installed (`crate::mods_store`). 0: such code waits until the game is started by the builder, and mods
    /// are read only.
    pub builder: c_int,
}

const NULL: *const c_char = core::ptr::null();

fn flag(b: bool) -> c_int {
    c_int::from(b)
}

fn count(n: usize) -> c_int {
    c_int::try_from(n).unwrap_or(c_int::MAX)
}

impl GameModSetting {
    /// A row with nothing in it (a row that has no debug key).
    #[must_use]
    pub const fn empty() -> Self {
        GameModSetting {
            id: NULL,
            label: NULL,
            help: NULL,
            kind: 0,
            scope: 0,
            restart: 0,
            secret: 0,
            editable: 0,
            noptions: 0,
            options: core::ptr::null(),
            min: 0.0,
            max: 0.0,
            step: 0.0,
            has_min: 0,
            has_max: 0,
            unit: NULL,
            max_length: 0,
            on: 0,
            number: 0.0,
            text: NULL,
            key: NULL,
            pad: NULL,
            is_default: 0,
        }
    }
}

impl GameModPage {
    /// A page with nothing in it (a row of the emulators' layout).
    #[must_use]
    pub const fn empty() -> Self {
        GameModPage {
            id: NULL,
            name: NULL,
            version: NULL,
            author: NULL,
            state: NULL,
            running: 0,
            settings: 0,
            permissions: 0,
            frame_ms: 0.0,
            frame_avg_ms: 0.0,
            status: 0,
            live: 0,
            can_restart: 0,
        }
    }
}

impl GameModPrompt {
    /// No prompt.
    #[must_use]
    pub const fn empty() -> Self {
        GameModPrompt {
            mod_id: NULL,
            mod_name: NULL,
            version: NULL,
            kind: 0,
            count: 0,
            names: core::ptr::null(),
            told: core::ptr::null(),
            risks: core::ptr::null(),
            serial: 0,
        }
    }
}

/// What a block owns: the strings and arrays its structs point into. Each is a heap buffer of its own, which moving
/// the owning `Vec` never moves.
#[derive(Default)]
struct Arena {
    strings: Vec<CString>,
    lists: Vec<Vec<*const c_char>>,
    ints: Vec<Vec<c_int>>,
    settings: Vec<Vec<GameModSetting>>,
    permissions: Vec<Vec<GameModPermission>>,
    keybinds: Vec<GameModKeybind>,
    args: Vec<Vec<GameModCommandArg>>,
    commands: Vec<GameModCommand>,
    hud: Vec<GameModHudRoot>,
}

impl Arena {
    /// A string kept (a NUL inside it dropped: no text here holds one).
    fn s(&mut self, t: &str) -> *const c_char {
        let c = CString::new(t.replace('\0', "")).unwrap_or_default();
        let p = c.as_ptr();
        self.strings.push(c);
        p
    }

    /// A list of strings kept: its pointer, null when empty.
    fn list(&mut self, items: impl IntoIterator<Item = impl AsRef<str>>) -> (c_int, *const *const c_char) {
        let v: Vec<*const c_char> = items.into_iter().map(|t| self.s(t.as_ref())).collect();
        if v.is_empty() {
            return (0, core::ptr::null());
        }
        let out = (count(v.len()), v.as_ptr());
        self.lists.push(v);
        out
    }

    fn ints(&mut self, v: Vec<c_int>) -> *const c_int {
        if v.is_empty() {
            return core::ptr::null();
        }
        let p = v.as_ptr();
        self.ints.push(v);
        p
    }

    fn setting(&mut self, row: &SettingRow) -> Option<GameModSetting> {
        let spec = &row.spec;
        let mut out = GameModSetting::empty();
        out.kind = match &spec.kind {
            SettingType::Toggle => 0,
            SettingType::Choice { .. } => 1,
            SettingType::Slider { .. } => 2,
            SettingType::Number { .. } => 3,
            SettingType::Text { .. } => 4,
            SettingType::Keybind => 5,
            SettingType::Color => 6,
            // (a native mod's button: the game's settings draw those, the page has no row for one)
            SettingType::Button => return None,
        };
        out.id = self.s(&spec.id);
        out.label = self.s(&spec.label);
        out.help = self.s(spec.help.as_deref().unwrap_or(""));
        out.scope = match spec.scope {
            SettingScope::Global => 0,
            SettingScope::Profile => 1,
            SettingScope::Save => 2,
        };
        out.restart = flag(spec.restart);
        out.secret = flag(spec.secret());
        out.editable = flag(row.editable);
        out.is_default = flag(row.is_default);
        let mut unit = "";
        match &spec.kind {
            SettingType::Choice { options } => (out.noptions, out.options) = self.list(options),
            SettingType::Slider { min, max, step, unit: u } => {
                (out.min, out.max, out.step, out.has_min, out.has_max) = (*min, *max, *step, 1, 1);
                unit = u.as_deref().unwrap_or("");
            }
            SettingType::Number { min, max, step, unit: u } => {
                out.min = min.unwrap_or(0.0);
                out.max = max.unwrap_or(0.0);
                out.step = *step;
                out.has_min = flag(min.is_some());
                out.has_max = flag(max.is_some());
                unit = u.as_deref().unwrap_or("");
            }
            SettingType::Text { max_length, .. } => out.max_length = count(*max_length),
            _ => {}
        }
        out.unit = self.s(unit);
        let v: serde_json::Value = serde_json::from_str(&row.value).unwrap_or(serde_json::Value::Null);
        out.on = flag(v.as_bool().unwrap_or(false));
        out.number = v.as_f64().unwrap_or(0.0);
        out.text = self.s(v.as_str().unwrap_or(""));
        out.key = self.s(v.get("key").and_then(serde_json::Value::as_str).unwrap_or(""));
        out.pad = self.s(v.get("pad").and_then(serde_json::Value::as_str).unwrap_or(""));
        Some(out)
    }

    fn permission(&mut self, p: &PermissionRow) -> GameModPermission {
        GameModPermission {
            name: self.s(&p.name),
            told: self.s(p.told),
            risk: risk_of(p.risk),
            optional: flag(p.optional),
            granted: flag(p.granted),
        }
    }

    fn row(&mut self, r: &TabRow, times: &FrameTimes) -> GameModRow {
        let (ndependents, dependents) = self.list(&r.dependents);
        let mut out = GameModRow {
            id: self.s(&r.id),
            detail: self.s(&r.detail),
            note: self.s(&r.note),
            enabled: flag(r.enabled),
            live: flag(r.live),
            system: flag(r.system),
            required: flag(r.required),
            asks: flag(r.asks),
            warning: self.s(&r.warning),
            build: flag(r.build),
            ndependents,
            dependents,
            has_page: 0,
            page: GameModPage::empty(),
            nsettings: 0,
            settings: core::ptr::null(),
            has_debug_key: 0,
            debug_key: GameModSetting::empty(),
            npermissions: 0,
            permissions: core::ptr::null(),
            cheats_folder: self.s(&r.cheats_folder),
            modules: self.s(&r.modules),
            changes: NULL,
        };
        let Some(p) = &r.page else { return out };
        let settings: Vec<GameModSetting> = p.settings.iter().filter_map(|s| self.setting(s)).collect();
        let permissions: Vec<GameModPermission> = p.permissions.iter().map(|x| self.permission(x)).collect();
        out.has_page = 1;
        out.changes = self.s(&p.changes);
        out.page = GameModPage {
            id: self.s(&p.id),
            name: self.s(&p.name),
            version: self.s(&p.version),
            author: self.s(&p.author),
            state: self.s(&p.state),
            running: flag(p.status == PageStatus::Running),
            settings: count(settings.len()),
            permissions: count(permissions.len()),
            frame_ms: 0.0,
            frame_avg_ms: 0.0,
            status: status_of(p.status),
            live: flag(p.live),
            can_restart: flag(p.can_restart),
        };
        // (a running script's time, as the runtime's last frame left it: 0 for one not running or not measured yet)
        if p.status == PageStatus::Running
            && let Some(&(last, avg)) = times.get(&p.id)
        {
            (out.page.frame_ms, out.page.frame_avg_ms) = (last, avg);
        }
        if let Some(d) = p.debug_key.as_ref().and_then(|d| self.setting(d)) {
            out.has_debug_key = 1;
            out.debug_key = d;
        }
        if !settings.is_empty() {
            out.nsettings = count(settings.len());
            out.settings = settings.as_ptr();
            self.settings.push(settings);
        }
        if !permissions.is_empty() {
            out.npermissions = count(permissions.len());
            out.permissions = permissions.as_ptr();
            self.permissions.push(permissions);
        }
        out
    }

    /// The Keybinds, Commands and HUD pages' lists, kept: their arrays are the arena's (each built once).
    fn shared(&mut self, v: &SharedView) {
        for b in &v.keybinds {
            let clashes: Vec<c_int> = b.clashes.iter().map(|&i| count(i)).collect();
            let k = GameModKeybind {
                mod_id: self.s(&b.mod_id),
                action: self.s(&b.action),
                label: self.s(&b.label),
                key: self.s(b.key.as_deref().unwrap_or("")),
                pad: self.s(b.pad.as_deref().unwrap_or("")),
                setting: flag(b.setting),
                nclashes: count(clashes.len()),
                clashes: self.ints(clashes),
            };
            self.keybinds.push(k);
        }
        for c in &v.commands {
            let args: Vec<GameModCommandArg> = c.args.iter().map(|a| self.arg(a)).collect();
            let (nargs, at) = (count(args.len()), if args.is_empty() { core::ptr::null() } else { args.as_ptr() });
            self.args.push(args);
            let cmd = GameModCommand {
                mod_id: self.s(&c.mod_id),
                id: self.s(&c.id),
                label: self.s(&c.label),
                help: self.s(&c.help),
                nargs,
                args: at,
            };
            self.commands.push(cmd);
        }
        for h in &v.hud {
            let root = GameModHudRoot {
                mod_id: self.s(&h.mod_id),
                key: self.s(&h.key),
                label: self.s(&h.label),
                region: c_int::from(h.region),
                moved_to: h.place.region.map_or(-1, c_int::from),
                hidden: flag(h.place.hidden),
            };
            self.hud.push(root);
        }
    }

    fn arg(&mut self, a: &CommandArg) -> GameModCommandArg {
        let mut out = GameModCommandArg {
            name: self.s(&a.name),
            label: self.s(&a.label),
            kind: 0,
            noptions: 0,
            options: core::ptr::null(),
            min: 0.0,
            max: 0.0,
            step: 0.0,
            on: flag(a.default.as_bool().unwrap_or(false)),
            number: a.default.as_f64().unwrap_or(0.0),
            text: self.s(a.default.as_str().unwrap_or("")),
        };
        match &a.kind {
            ArgKind::Toggle => {}
            ArgKind::Choice(options) => {
                out.kind = 1;
                (out.noptions, out.options) = self.list(options);
                let at = options.iter().position(|o| Some(o.as_str()) == a.default.as_str()).unwrap_or(0);
                out.number = f64::from(count(at));
            }
            ArgKind::Number { min, max, step } => (out.kind, out.min, out.max, out.step) = (2, *min, *max, *step),
            ArgKind::Text => out.kind = 3,
        }
        out
    }

    fn prompt(&mut self, p: &PromptView) -> GameModPrompt {
        let (count, names) = self.list(p.asked.iter().map(|a| a.name.as_str()));
        let (_, told) = self.list(p.asked.iter().map(|a| a.told));
        let risks = self.ints(p.asked.iter().map(|a| risk_of(a.risk)).collect());
        GameModPrompt {
            mod_id: self.s(&p.mod_id),
            mod_name: self.s(&p.mod_name),
            version: self.s(&p.version),
            kind: prompt_kind(p.kind),
            count,
            names,
            told,
            risks,
            serial: p.serial,
        }
    }
}

/// One snapshot as C: the struct and everything it points to.
struct Block {
    snapshot: GameModsSnapshot,
    /// The rows' array (kept apart from the arena: the snapshot points at it).
    _rows: Vec<GameModRow>,
    _arena: Arena,
    /// The snapshot it was built from (the next call builds again only for a newer one).
    source: Arc<TabSnapshot>,
}

// SAFETY: a block's raw pointers point only into its own heap buffers (the arena's strings and arrays, its rows),
// which live exactly as long as it does and are never written after it is built; it moves between threads only
// under BLOCKS' lock.
unsafe impl Send for Block {}

impl Block {
    fn build(source: Arc<TabSnapshot>, serial: u64, times: &FrameTimes) -> Box<Block> {
        let mut arena = Arena::default();
        let rows: Vec<GameModRow> = source.rows.iter().map(|r| arena.row(r, times)).collect();
        let prompt = source.prompt.as_ref().map(|p| arena.prompt(p));
        arena.shared(&source.shared);
        let snapshot = GameModsSnapshot {
            serial,
            edits: source.edits,
            changed: source.changed,
            list_bad: flag(source.list_bad),
            unsaved: flag(source.unsaved),
            count: count(rows.len()),
            rows: if rows.is_empty() { core::ptr::null() } else { rows.as_ptr() },
            has_prompt: flag(prompt.is_some()),
            prompt: prompt.unwrap_or(GameModPrompt::empty()),
            nkeybinds: 0,
            keybinds: core::ptr::null(),
            ncommands: 0,
            commands: core::ptr::null(),
            nhud: 0,
            hud: core::ptr::null(),
            shared_refused: count(source.shared.refused),
            reload_paths: source.reload.paths,
            reload_busy: flag(source.reload.busy),
            reload_why: arena.s(&source.reload.why),
            safe_start: c_int::from(safe_start_of(&source)),
            nrebuild: count(source.rebuild.len()),
            builder: flag(crate::builder_link::link().is_some()),
        };
        let mut snapshot = snapshot;
        let list = |n: usize| (count(n), n > 0);
        if let (n, true) = list(arena.keybinds.len()) {
            (snapshot.nkeybinds, snapshot.keybinds) = (n, arena.keybinds.as_ptr());
        }
        if let (n, true) = list(arena.commands.len()) {
            (snapshot.ncommands, snapshot.commands) = (n, arena.commands.as_ptr());
        }
        if let (n, true) = list(arena.hud.len()) {
            (snapshot.nhud, snapshot.hud) = (n, arena.hud.as_ptr());
        }
        Box::new(Block { snapshot, _rows: rows, _arena: arena, source })
    }
}

/// Each running script mod's time in the last frame and its running average, in ms, by its id.
pub type FrameTimes = BTreeMap<String, (f64, f64)>;

/// The scripts' times the runtime published last (its acquire phase, while the tab is read), and whether the tab was
/// read since the last publish (so a closed tab costs the runtime nothing).
static TIMES: Mutex<FrameTimes> = Mutex::new(BTreeMap::new());
static TIMES_WANTED: AtomicBool = AtomicBool::new(false);

/// Whether the Mods tab was read since the last call: the runtime's frame then publishes the scripts' times
/// ([`set_frame_times`]). The main thread.
pub fn frame_times_wanted() -> bool {
    TIMES_WANTED.swap(false, Ordering::Relaxed)
}

/// The scripts' times now, from the runtime's stats (`script::ModStats`): the next snapshot's pages show them.
pub fn set_frame_times(times: FrameTimes) {
    *TIMES.lock().unwrap_or_else(PoisonError::into_inner) = times;
}

/// The newest block and the one before it.
struct Blocks {
    now: Option<Box<Block>>,
    before: Option<Box<Block>>,
    serial: u64,
}

static BLOCKS: Mutex<Blocks> = Mutex::new(Blocks { now: None, before: None, serial: 0 });
static TAB: OnceLock<TabHandle> = OnceLock::new();

/// The loader's tab, given once by `game_init` after the scan.
pub fn set_tab(tab: TabHandle) {
    let _ = TAB.set(tab);
}

fn tab() -> Option<&'static TabHandle> {
    TAB.get()
}

/// The builder said `profile_changed`: the loader reads the profile again at the next acquire phase.
pub(crate) fn profile_changed() {
    if let Some(t) = tab() {
        t.edit(Edit::ProfileChanged);
    }
}

/// The newest snapshot of the tab (none before `game_init`'s scan: an empty one).
pub(crate) fn latest(reading: bool) -> Arc<TabSnapshot> {
    static EMPTY: OnceLock<Arc<TabSnapshot>> = OnceLock::new();
    tab().map_or_else(|| Arc::clone(EMPTY.get_or_init(Arc::default)), |t| t.snapshot(reading))
}

/// The newest rows as C (`reading` 1: the tab is open, its rows built again each frame while it is). The renderer's
/// menu thread, one caller; every string and array stays valid until the next call.
#[unsafe(no_mangle)]
pub extern "C" fn game_mods_snapshot(reading: c_int) -> *const GameModsSnapshot {
    if reading != 0 {
        TIMES_WANTED.store(true, Ordering::Relaxed);
    }
    let source = latest(reading != 0);
    crate::mods_store::pump();
    let mut b = BLOCKS.lock().unwrap_or_else(PoisonError::into_inner);
    let fresh = b.now.as_ref().is_some_and(|n| Arc::ptr_eq(&n.source, &source));
    if !fresh {
        b.serial += 1;
        let times = TIMES.lock().unwrap_or_else(PoisonError::into_inner).clone();
        let block = Block::build(source, b.serial, &times);
        let was = b.now.replace(block);
        b.before = was;
    }
    b.now.as_ref().map_or(core::ptr::null(), |n| core::ptr::from_ref(&n.snapshot))
}

/// Text the C handed over: `None` for null or text that is not UTF-8.
///
/// # Safety
///
/// `p` must be null or NUL-terminated, valid for the call.
unsafe fn text<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    // SAFETY: the caller's contract.
    unsafe { CStr::from_ptr(p) }.to_str().ok()
}

/// The Safe start as the tab says it: 0 none, 1 set for the game (`HOS_NO_MODS`), 2 the tab's, asked for this start.
#[must_use]
pub fn safe_start_of(snap: &TabSnapshot) -> u8 {
    match (snap.safe_start, crate::safe_start::taken()) {
        (false, _) => 0,
        (true, false) => 1,
        (true, true) => 2,
    }
}

/// An edit queued for the main thread's next acquire phase (none before `game_init`'s scan).
pub fn queue(e: Edit) {
    if let Some(t) = tab() {
        t.edit(e);
    }
}

/// `game_mod_edit`'s op for the reload of the map (the list's first line; no row: its id is not read).
pub const OP_RELOAD_MAP: c_int = 6;
/// Its op for Safe start at the next start, once (the list's Safe start, before the menu's restart; no row).
pub const OP_SAFE_START: c_int = 7;

/// The edit `game_mod_edit`'s op names: 0 off, 1 on, 2 up a place, 3 down a place, 4 accept its code's warning, 5
/// start again; `None` for another op (the tab's own, [`OP_RELOAD_MAP`] and [`OP_SAFE_START`], are no row's edit).
#[must_use]
pub fn edit_of(id: &str, op: c_int) -> Option<Edit> {
    let id = id.to_owned();
    Some(match op {
        0 | 1 => Edit::Switch { id, on: op == 1 },
        2 | 3 => Edit::Move { id, up: op == 2 },
        4 => Edit::Accept { id },
        5 => Edit::Restart { id },
        _ => return None,
    })
}

/// An edit of a row, queued for the next acquire phase (the menu's thread): op as [`edit_of`] says. The tab's own
/// actions are made at once, from any thread: [`OP_RELOAD_MAP`] asks for the reload of the map (made at the next frame;
/// nothing when none is offered or one is under way), [`OP_SAFE_START`] does nothing (a safe start is the builder's, [`crate::safe_start`]).
///
/// # Safety
///
/// `id` must be null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_edit(id: *const c_char, op: c_int) {
    match op {
        OP_RELOAD_MAP => {
            if api::services::reload::RELOAD.now() {
                host_sys::log::info("mods: the Mods tab reloads the map");
            }
            return;
        }
        OP_SAFE_START => {
            // (a safe start comes from the builder alone, LONGSHOT_SAFE_START: the tab's line only says how)
            return;
        }
        _ => {}
    }
    // SAFETY: the caller's contract.
    let Some(id) = (unsafe { text(id) }) else { return };
    // (with a channel, the code's warning is the builder's to ask, in its own window: request_trust)
    if op == 4 && crate::builder_link::link().is_some() {
        crate::mods_store::with(|p| p.trust(crate::builder_link::link(), id));
        return;
    }
    if let (Some(t), Some(e)) = (tab(), edit_of(id, op)) {
        t.edit(e);
    }
}

/// Whether `json` (`None`: its default again) is a value the newest snapshot's row `id` takes for its setting `key`
/// now (its debug key's row is `$debugKey`): the setting is there, editable, and the value is one of its values.
#[must_use]
pub fn setting_ok(snap: &TabSnapshot, id: &str, key: &str, json: Option<&str>) -> bool {
    let Some(page) = snap.rows.iter().find(|r| r.id == id).and_then(|r| r.page.as_ref()) else { return false };
    let row = if key == DEBUG_KEY { page.debug_key.as_ref() } else { page.settings.iter().find(|s| s.spec.id == key) };
    let Some(row) = row.filter(|r| r.editable && !matches!(r.spec.kind, SettingType::Button)) else { return false };
    match json {
        None => true,
        Some(j) => serde_json::from_str::<serde_json::Value>(j)
            .is_ok_and(|v| api::manifest::setting::value_ok(&row.spec, &v).is_ok()),
    }
}

/// `game_mod_setting_set`'s key for a command of the palette run: its JSON `{ "id": <command>, "args": {...} }`.
pub const COMMAND_KEY: &str = "$command";
/// Its key for one of the mod's HUD roots moved or hidden: `{ "key": <root>, "region": <name> | null, "hidden": bool }`.
pub const HUD_KEY: &str = "$hud";

/// The Commands or HUD page's edit a `game_mod_setting_set` of [`COMMAND_KEY`] or [`HUD_KEY`] makes (checked again
/// on the main thread), `None` when its JSON is not one.
#[must_use]
pub fn shared_edit(id: &str, key: &str, json: Option<&str>) -> Option<Edit> {
    let v: serde_json::Value = serde_json::from_str(json?).ok()?;
    let o = v.as_object()?;
    let text = |k: &str| o.get(k).and_then(serde_json::Value::as_str).map(str::to_owned);
    if key == COMMAND_KEY {
        let args = o.get("args").cloned().unwrap_or(serde_json::Value::Null);
        return Some(Edit::Command { id: id.to_owned(), command: text("id")?, args: args.to_string() });
    }
    let region = match o.get("region") {
        None | Some(serde_json::Value::Null) => None,
        Some(r) => Some(u8::try_from(REGION_NAMES.iter().position(|n| Some(*n) == r.as_str())?).ok()?),
    };
    let hidden = o.get("hidden").and_then(serde_json::Value::as_bool).unwrap_or(false);
    Some(Edit::Hud { id: id.to_owned(), key: text("key")?, place: HudPlace { region, hidden } })
}

/// A mod's setting's new value as JSON (null: its default again): 1 queued, 0 not one of its values (or not a
/// setting it has, or not editable now). Its debug key's row is key `$debugKey`.
/// [`COMMAND_KEY`] runs a command of the palette and [`HUD_KEY`] moves a HUD root (the Commands and HUD pages).
///
/// # Safety
///
/// `id` and `key` must be null or NUL-terminated; `json` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_setting_set(id: *const c_char, key: *const c_char, json: *const c_char) -> c_int {
    // SAFETY: the caller's contract.
    let (Some(id), Some(key)) = (unsafe { text(id) }, unsafe { text(key) }) else { return 0 };
    let json = if json.is_null() {
        None
    } else {
        // SAFETY: the caller's contract. (Text that is not UTF-8 is no JSON value.)
        let Some(j) = (unsafe { text(json) }) else { return 0 };
        Some(j)
    };
    let Some(t) = tab() else { return 0 };
    if key == COMMAND_KEY || key == HUD_KEY {
        return match shared_edit(id, key, json) {
            Some(e) => {
                t.edit(e);
                1
            }
            None => 0,
        };
    }
    if !setting_ok(&t.snapshot(false), id, key, json) {
        return 0;
    }
    t.edit(Edit::Setting { id: id.to_owned(), key: key.to_owned(), json: json.map(str::to_owned) });
    1
}

/// An optional permission switched on a mod's page (the menu's thread; made at the next acquire phase).
///
/// # Safety
///
/// `id` and `name` must be null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_permission_set(id: *const c_char, name: *const c_char, on: c_int) {
    // SAFETY: the caller's contract.
    let (Some(id), Some(name)) = (unsafe { text(id) }, unsafe { text(name) }) else { return };
    // (with a channel, a grant is the builder's to ask in its window and write: request_trust with the permission)
    if on != 0 && crate::builder_link::link().is_some() {
        crate::mods_store::with(|p| p.grant(crate::builder_link::link(), id, &[name.to_owned()]));
        return;
    }
    if let Some(t) = tab() {
        t.edit(Edit::Permission { id: id.to_owned(), name: name.to_owned(), on: on != 0 });
    }
}

/// The player's answer to the prompt numbered `serial` (ignored when it is not the one waiting any more; made at the
/// next acquire phase).
#[unsafe(no_mangle)]
pub extern "C" fn game_mod_prompt_answer(serial: u32, allow: c_int) {
    if let Some(t) = tab() {
        t.edit(Edit::Answer { serial, allow: allow != 0 });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use api::loader::tab::Page;
    use api::manifest::SettingSpec;
    use api::perms::Asked;

    fn spec(id: &str, kind: SettingType) -> SettingSpec {
        SettingSpec {
            id: id.into(),
            label: format!("The {id}"),
            help: None,
            kind,
            scope: SettingScope::Profile,
            restart: false,
            default: serde_json::Value::Null,
            store: api::settings::Store::Profile,
            place: None,
            preset_exempt: false,
            shown_if: None,
            hints: Vec::new(),
            default_text: None,
            legacy_option: None,
            legacy_id: None,
        }
    }

    fn snapshot() -> TabSnapshot {
        let slider = SettingRow {
            spec: spec("speed", SettingType::Slider { min: 1.0, max: 5.0, step: 1.0, unit: Some("x".into()) }),
            value: "3".into(),
            is_default: false,
            editable: true,
        };
        let keybind = SettingRow {
            spec: spec("open", SettingType::Keybind),
            value: r#"{"key":"F2","pad":null}"#.into(),
            is_default: true,
            editable: true,
        };
        let locked = SettingRow {
            spec: spec("slot", SettingType::Toggle),
            value: "true".into(),
            is_default: true,
            editable: false,
        };
        let page = Page {
            id: "a/hud".into(),
            name: "HUD".into(),
            version: "1.0.0".into(),
            author: String::new(),
            state: "Running.".into(),
            status: PageStatus::Running,
            live: true,
            can_restart: false,
            settings: vec![slider, keybind, locked],
            debug_key: None,
            changes: "Turned off: 2 changes undone.".into(),
            permissions: vec![PermissionRow {
                name: "storage".into(),
                optional: false,
                told: "keeps its own files",
                risk: "low",
                granted: true,
                switchable: false,
            }],
        };
        let row = |id: &str, page: Option<Page>| TabRow {
            id: id.into(),
            detail: "What it is.".into(),
            note: String::new(),
            enabled: true,
            live: page.is_some(),
            system: false,
            required: false,
            asks: false,
            warning: String::new(),
            build: id == "local/fps",
            dependents: vec!["Map".into()],
            page,
            cheats_folder: if id == "local/fps" { "fps".into() } else { String::new() },
            modules: if id == "local/fps" { "Code module subsdk0: built in.".into() } else { String::new() },
        };
        TabSnapshot {
            rows: vec![row("a/hud", Some(page)), row("local/fps", None)],
            edits: 4,
            prompt: Some(PromptView {
                serial: 7,
                kind: PromptKind::Start,
                mod_id: "a/hud".into(),
                mod_name: "HUD".into(),
                version: "1.0.0".into(),
                asked: vec![Asked { name: "net:example.org".into(), told: "talks to example.org", risk: "high" }],
            }),
            changed: 9,
            rebuild: vec!["local/fps".into()],
            list_bad: false,
            unsaved: true,
            shared: shared(),
            reload: api::services::reload::Offer { paths: 2, busy: false, why: "not in a destination".into() },
            safe_start: true,
        }
    }

    fn shared() -> SharedView {
        use api::services::shared::{Command, HudRoot, KeyBinding};
        let b = |m: &str, a: &str, key: &str, clashes: Vec<usize>| KeyBinding {
            mod_id: m.into(),
            action: a.into(),
            label: format!("The {a}"),
            key: Some(key.into()),
            pad: None,
            setting: true,
            clashes,
        };
        SharedView {
            keybinds: vec![b("a/hud", "open", "F2", vec![1]), b("b/map", "map", "F2", vec![0])],
            commands: vec![Command {
                mod_id: "a/hud".into(),
                id: "spawn".into(),
                label: "Spawn".into(),
                help: String::new(),
                args: vec![CommandArg {
                    name: "kind".into(),
                    label: "Kind".into(),
                    kind: ArgKind::Choice(vec!["Octorok".into(), "Keese".into()]),
                    default: serde_json::json!("Keese"),
                }],
            }],
            hud: vec![HudRoot {
                mod_id: "a/hud".into(),
                key: "#1".into(),
                label: "HUD".into(),
                region: 1,
                place: HudPlace { region: Some(8), hidden: true },
            }],
            refused: 2,
        }
    }

    // SAFETY (the tests' reads): the block's pointers are its own and it lives for the test.
    fn s(p: *const c_char) -> String {
        // SAFETY: a string of the block, NUL-terminated.
        unsafe { CStr::from_ptr(p) }.to_string_lossy().into_owned()
    }

    #[test]
    fn a_snapshot_becomes_the_c_block() {
        let times = FrameTimes::from([("a/hud".to_owned(), (1.25, 0.5))]);
        let b = Block::build(Arc::new(snapshot()), 3, &times);
        let c = &b.snapshot;
        assert_eq!((c.serial, c.edits, c.changed, c.list_bad, c.unsaved, c.count), (3, 4, 9, 0, 1, 2));
        assert_eq!((c.reload_paths, c.reload_busy, s(c.reload_why)), (2, 0, "not in a destination".into()));
        assert_eq!((c.safe_start, c.nrebuild), (1, 1));
        // SAFETY: count rows, the block's own.
        let rows = unsafe { core::slice::from_raw_parts(c.rows, 2) };
        assert_eq!(s(rows[0].id), "a/hud");
        assert_eq!((rows[0].has_page, rows[1].has_page, rows[1].build), (1, 0, 1));
        assert_eq!(
            (s(rows[0].cheats_folder), s(rows[1].cheats_folder)),
            (String::new(), "fps".into()),
            "its cheats' folder"
        );
        assert_eq!(s(rows[1].modules), "Code module subsdk0: built in.");
        assert_eq!(s(rows[0].changes), "Turned off: 2 changes undone.");
        assert!(rows[1].changes.is_null(), "no page: no line");
        assert_eq!(rows[0].ndependents, 1);
        // SAFETY: ndependents strings.
        assert_eq!(s(unsafe { *rows[0].dependents }), "Map");
        let page = &rows[0].page;
        assert_eq!((page.status, page.running, page.settings, page.permissions), (2, 1, 3, 1));
        assert!((page.frame_ms - 1.25).abs() < 1e-9 && (page.frame_avg_ms - 0.5).abs() < 1e-9, "its script's times");
        // SAFETY: nsettings rows.
        let settings = unsafe { core::slice::from_raw_parts(rows[0].settings, 3) };
        assert_eq!((settings[0].kind, settings[0].has_max), (2, 1));
        assert!((settings[0].number - 3.0).abs() < 1e-9);
        assert_eq!(s(settings[0].unit), "x");
        assert_eq!((settings[1].kind, s(settings[1].key), s(settings[1].pad)), (5, "F2".into(), String::new()));
        assert_eq!((settings[2].on, settings[2].editable), (1, 0));
        // SAFETY: npermissions rows.
        let perm = unsafe { &*rows[0].permissions };
        assert_eq!((s(perm.name), perm.risk, perm.granted), ("storage".into(), 0, 1));
        assert_eq!((c.has_prompt, c.prompt.serial, c.prompt.kind, c.prompt.count), (1, 7, 1, 1));
        // SAFETY: count risks.
        assert_eq!(unsafe { *c.prompt.risks }, 2);
    }

    #[test]
    fn the_shared_pages_become_the_c_block() {
        let b = Block::build(Arc::new(snapshot()), 1, &FrameTimes::new());
        let c = &b.snapshot;
        assert_eq!((c.nkeybinds, c.ncommands, c.nhud, c.shared_refused), (2, 1, 1, 2));
        // SAFETY: nkeybinds bindings, each nclashes places.
        let keys = unsafe { core::slice::from_raw_parts(c.keybinds, 2) };
        assert_eq!((s(keys[1].mod_id), s(keys[1].key), keys[1].nclashes), ("b/map".into(), "F2".into(), 1));
        // SAFETY: as above.
        assert_eq!(unsafe { *keys[1].clashes }, 0);
        // SAFETY: ncommands commands, nargs arguments.
        let cmd = unsafe { &*c.commands };
        assert_eq!((s(cmd.id), cmd.nargs), ("spawn".into(), 1));
        // SAFETY: as above.
        let arg = unsafe { &*cmd.args };
        assert_eq!((arg.kind, arg.noptions, arg.number), (1, 2, 1.0), "a choice, its default the second");
        // SAFETY: nhud roots.
        let hud = unsafe { &*c.hud };
        assert_eq!((s(hud.key), hud.region, hud.moved_to, hud.hidden), ("#1".into(), 1, 8, 1));
    }

    #[test]
    fn the_shared_pages_edits_are_read_from_their_json() {
        assert_eq!(
            shared_edit("a/b", COMMAND_KEY, Some(r#"{"id":"spawn","args":{"n":2}}"#)),
            Some(Edit::Command { id: "a/b".into(), command: "spawn".into(), args: r#"{"n":2}"#.into() })
        );
        assert_eq!(shared_edit("a/b", COMMAND_KEY, Some(r#"{"args":{}}"#)), None);
        assert_eq!(
            shared_edit("a/b", HUD_KEY, Some(r##"{"key":"#1","region":"bottom","hidden":false}"##)),
            Some(Edit::Hud { id: "a/b".into(), key: "#1".into(), place: HudPlace { region: Some(7), hidden: false } })
        );
        assert_eq!(shared_edit("a/b", HUD_KEY, Some(r##"{"key":"#1","region":"nowhere"}"##)), None);
        assert_eq!(shared_edit("a/b", HUD_KEY, None), None);
    }

    #[test]
    fn ops_are_edits_by_id() {
        assert_eq!(edit_of("a/b", 0), Some(Edit::Switch { id: "a/b".into(), on: false }));
        assert_eq!(edit_of("a/b", 3), Some(Edit::Move { id: "a/b".into(), up: false }));
        assert_eq!(edit_of("a/b", 4), Some(Edit::Accept { id: "a/b".into() }));
        assert_eq!(edit_of("a/b", 5), Some(Edit::Restart { id: "a/b".into() }));
        assert_eq!(edit_of("a/b", OP_RELOAD_MAP), None, "the tab's own: no row's edit");
        assert_eq!(edit_of("a/b", OP_SAFE_START), None);
    }

    #[test]
    fn a_settings_value_is_checked_before_it_is_queued() {
        let snap = snapshot();
        assert!(setting_ok(&snap, "a/hud", "speed", Some("4")));
        assert!(!setting_ok(&snap, "a/hud", "speed", Some("9")), "past its highest");
        assert!(!setting_ok(&snap, "a/hud", "speed", Some("not json")));
        assert!(setting_ok(&snap, "a/hud", "speed", None), "its default again");
        assert!(!setting_ok(&snap, "a/hud", "slot", Some("false")), "not editable now");
        assert!(!setting_ok(&snap, "a/hud", "nothing", None));
        assert!(!setting_ok(&snap, "local/fps", "speed", None), "no page");
    }

    #[test]
    fn a_page_not_running_has_no_frame_time() {
        let mut snap = snapshot();
        if let Some(p) = snap.rows[0].page.as_mut() {
            p.status = PageStatus::Stopped;
        }
        let times = FrameTimes::from([("a/hud".to_owned(), (1.25, 0.5))]);
        let b = Block::build(Arc::new(snap), 1, &times);
        // SAFETY: the block's own first row.
        let page = unsafe { &(*b.snapshot.rows).page };
        assert_eq!((page.frame_ms, page.frame_avg_ms), (0.0, 0.0));
    }
}
