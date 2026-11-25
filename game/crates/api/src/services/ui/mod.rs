//! `longshot/ui`'s channel, the game side's half (Modding API spec 11; `host/modapi/ui.c`, `ui_images.c`): each mod's
//! retained tree, the batches of ops its reconciler commits, the surfaces they are mounted on, the slots other mods
//! fill, the snapshot the renderer draws, and the events the renderer gives back. The contract is
//! `docs/modding/ui-channel.md`; the players' guide `ui.md`.
//!
//! - [`tree`]: a mod's arena; [`ops`]: a batch checked and applied whole; [`props`]: the elements and their props;
//!   [`canvas`]: draw lists; [`images`]: a mod's PNGs, decoded on the `lsmod-images` thread; [`snapshot`]: the typed
//!   snapshot and the numbers of `gpu/vk/modui_snapshot.h`.
//! - The natives (group `Ui`): `commit(ops)` ([`Services::ui_commit`]), `onEvents(fn)` and `requestFlush(fn)`.
//! - Its points in [`Services::frame`]: [`Services::ui_frame_begin`] before the `frame` event (each mod's events of
//!   the last frame to its `onEvents`), [`Services::ui_update_end`] after the together step (each mod's `requestFlush`
//!   once, in load order), and [`Services::ui_frame_end`] at the frame's end (a new snapshot when anything changed,
//!   handed to the host's [`super::host::UiSink`]).
//!
//! Everything here runs on the main thread. With no mod's UI nothing runs: no snapshot, no thread.

pub mod canvas;
pub mod images;
pub mod ops;
pub mod props;
pub mod snapshot;
pub mod tree;

use std::collections::{BTreeMap, HashMap, HashSet};
use std::sync::Arc;

use game_sites::MainThread;

use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult};
use crate::script::ScriptHost;
use crate::value::{CallbackId, Value};

use self::ops::{Commit, Counters, UiGrants};
use self::props::{Element, P, S, WorldAt};
use self::snapshot::{ModEntry, Node as SnapNode, Snapshot, Surface, event, flag, occlude, value};
use self::tree::{ModUi, Surf};
use super::Services;
use super::shared::HudPlace;

/// Nodes a mod has at once (the spec's 12.6: 2,000 elements; a string's Text counts).
pub const NODES: usize = 2000;
/// Ops in one batch: a whole tree, made, given its text, inserted and mounted, fits.
pub const OPS: usize = 4 * NODES + 192;
/// A Text's text, a TextInput's value, at most bytes.
pub const TEXT_BYTES: usize = 4096;
/// One node's props, at most (their strings' bytes and 16 for each prop given).
pub const PROPS_BYTES: usize = 8192;
/// A tree's depth, root included; also the depth composed across slots.
pub const DEPTH: usize = 64;
/// Windows a mod has mounted.
pub const WINDOWS: usize = 4;
/// HUD roots a mod has mounted.
pub const HUD_ROOTS: usize = 8;
/// Roots a mod has mounted into slots.
pub const SLOT_FILLS: usize = 16;
/// World roots a mod has mounted.
pub const WORLD_ROOTS: usize = 64;
/// A World root's `maxDistance` at most, metres (its default 30).
pub const WORLD_FAR: f64 = 1000.0;
/// A World root's `metres`, at least.
pub const WORLD_METRES_MIN: f64 = 0.05;
/// And at most.
pub const WORLD_METRES_MAX: f64 = 100.0;
/// Slots a mod declares.
pub const SLOTS: usize = 64;
/// A batch's JSON text, at most bytes.
pub const BATCH_BYTES: usize = 1 << 20;
/// A mod's first flush may run this long (part of its start, not counted in its frame).
pub const FIRST_FLUSH_NS: i64 = 50_000_000;
/// Events waiting for the next frame, all mods together; more are dropped and counted.
pub const EVENTS: usize = 256;
/// Values one array or object of a batch may hold: twice the ops or a canvas's commands, so one over its cap is refused
/// by name.
pub const MEMBERS: usize = 2 * if OPS > canvas::CANVAS_CMDS { OPS } else { canvas::CANVAS_CMDS };

/// A World root's `maxDistance` when it gives none, metres.
const WORLD_DISTANCE: f32 = 30.0;
/// The share of `maxDistance` a World root fades out over when it gives no `fade`.
const WORLD_FADE_SHARE: f32 = 0.2;
/// Between two of the World roots' lines in the log.
const WORLD_LOG_NS: i64 = 1_000_000_000;
/// A first flush longer than this is said in the log.
const FIRST_FLUSH_SAID_NS: i64 = 2_000_000;

/// An event of the renderer's, for the mod that owns a node (`MkwVkUiEvent`, its text copied).
#[derive(Debug, Clone, PartialEq)]
pub struct UiEvent {
    /// The mod's UI's serial ([`ModEntry::serial`]).
    pub mod_serial: u32,
    /// The mod's node id.
    pub node: u32,
    /// [`event`].
    pub kind: u8,
    /// [`value`].
    pub value_kind: u8,
    /// Its numbers.
    pub a: f64,
    /// Likewise.
    pub b: f64,
    /// A text's, a pointer's kind.
    pub text: Option<String>,
}

/// An event kind's name as the reconciler gets it.
#[must_use]
pub fn event_name(kind: u8) -> &'static str {
    const NAMES: [&str; 15] = [
        "", "press", "change", "submit", "focus", "blur", "close", "layout", "occluded", "move", "resize", "pointer",
        "open", "", "reset",
    ];
    NAMES.get(usize::from(kind)).copied().unwrap_or("")
}

/// The UI service's state: every mod's UI, and the snapshots' numbers.
#[derive(Debug, Default)]
pub struct UiService {
    mods: BTreeMap<ModId, ModUi>,
    next_serial: u32,
    counters: Counters,
    /// Something changed since the last snapshot.
    dirty: bool,
    /// The game hides its HUD, as the last snapshot was built with.
    hud_hidden: bool,
    snap_serial: u64,
    layout_serial: u64,
    /// The last snapshot built.
    last: Option<Arc<Snapshot>>,
    /// The mods whose slot fillers the last snapshot built left out: their slots' owners have a UI, and no tree of theirs
    /// holds the slot now (the menu shows another tab than the Mods tab system/mods-tab fills). `Services::ui_slot_hidden`
    slot_hidden: HashSet<ModId>,
    /// Snapshots built and their nodes, for the inspector.
    pub(crate) snapshots: u64,
    told_dropped: u64,
    told_deep: bool,
    world_log_next: i64,
}

impl UiService {
    fn ui_of(&mut self, id: &ModId) -> (&mut ModUi, bool) {
        let made = !self.mods.contains_key(id);
        if made {
            self.next_serial += 1;
            self.mods.insert(id.clone(), ModUi::new(self.next_serial));
        }
        (self.mods.get_mut(id).expect("made above"), made)
    }

    /// A mod's UI (tests and the inspector).
    #[must_use]
    pub fn mod_ui(&self, id: &ModId) -> Option<&ModUi> {
        self.mods.get(id)
    }

    /// The last snapshot built.
    #[must_use]
    pub fn last(&self) -> Option<&Arc<Snapshot>> {
        self.last.as_ref()
    }
}

impl Services {
    fn ui_grants(&self, id: &ModId) -> UiGrants {
        UiGrants {
            hud: self.holds(id, "ui.hud"),
            window: self.holds(id, "ui.window"),
            settings: self.holds(id, "ui.settings"),
            world: self.holds(id, "gfx.world"),
        }
    }

    /// A mod's UI made at its first use: its journal entry gives it back when the mod stops.
    fn ui_made(&self, main: &MainThread, id: &ModId) {
        let made = self.ui.borrow_mut().ui_of(id).1;
        if made {
            let owner = id.clone();
            let key = self.live_add(main, id, "its UI".into(), move |s, _| s.ui_gone(&owner));
            if let Some(u) = self.ui.borrow_mut().mods.get_mut(id) {
                u.live_key = Some(key);
            }
        }
    }

    /// A batch of ops (JSON text) applied to mod `id`'s tree with its grants now: `Ok(ops)` applied, `Err(why)`
    /// refused, nothing changed (the caller makes it a fault, or the native mod's error).
    pub fn ui_commit_text(&self, main: &MainThread, id: &ModId, grants: UiGrants, text: &str) -> Result<usize, String> {
        if !self.runs(id) && !self.is_test_runner(id) {
            return Err("the mod is stopped".into());
        }
        self.ui_made(main, id);
        let t0 = host_sys::time::now_ns();
        let mut g = self.ui.borrow_mut();
        let UiService { mods, counters, dirty, .. } = &mut *g;
        let u = mods.get_mut(id).expect("made above");
        let r = ops::commit(Commit { ui: u, grants, counters }, text);
        let took = host_sys::time::now_ns() - t0;
        u.flush_ns += took;
        u.flush_bytes += text.len();
        u.cost.commits += 1;
        u.cost.bytes += i64::try_from(text.len()).unwrap_or(i64::MAX);
        u.cost.apply_ns += took;
        if let Ok(n) = r {
            u.flush_ops += n;
            u.cost.ops += i64::try_from(n).unwrap_or(0);
            *dirty = true;
        }
        r
    }

    fn is_test_runner(&self, id: &ModId) -> bool {
        id.as_str().starts_with("tests:") || is_engine(id)
    }

    /// A tree of the engine's own (`engine:<name>`, [`ENGINE_PREFIX`]): no mod, never in the mods' list, the profile or
    /// the trust file, drawn after the mods. Its ops are checked as a mod's with the settings page's grant alone (the
    /// Insert menu's fallback, `longshot-game`'s `menu_fallback`).
    pub fn engine_ui_commit(&self, main: &MainThread, id: &ModId, ops: &str) -> Result<usize, String> {
        if !is_engine(id) {
            return Err(format!("{id} is no engine tree's id ({ENGINE_PREFIX}...)"));
        }
        let grants = UiGrants { hud: false, window: false, settings: true, world: false };
        self.ui_commit_text(main, id, grants, ops)
    }

    /// The renderer's events for an engine tree's nodes since they were last taken.
    pub fn engine_ui_take_events(&self, id: &ModId) -> Vec<UiEvent> {
        self.ui.borrow_mut().mods.get_mut(id).map(|u| std::mem::take(&mut u.native_events)).unwrap_or_default()
    }

    /// `commit(ops)` (the native of `longshot/ui`): `ops` an array's JSON text (the engine stringified it) or the
    /// text the script gave. `true` applied; `false` refused, and the refusal is a fault of the mod's ("longshot/ui
    /// commit", "op 3 (insert): ...").
    pub fn ui_commit(&self, cx: &mut CallCx<'_>, text: &str) -> ApiResult<bool> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        match self.ui_commit_text(main, &id, self.ui_grants(&id), text) {
            Ok(_) => Ok(true),
            Err(why) => {
                cx.host.fault("longshot/ui commit", &why);
                Ok(false)
            }
        }
    }

    /// `onEvents(fn)` (`None`: null): the function given each frame's events; the one before let go.
    pub fn ui_on_events(&self, cx: &mut CallCx<'_>, f: Option<CallbackId>) -> ApiResult<()> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        self.ui_made(main, &id);
        let old = {
            let mut g = self.ui.borrow_mut();
            let u = g.ui_of(&id).0;
            std::mem::replace(&mut u.on_events, f)
        };
        if let Some(cb) = f {
            cx.host.keep(cb);
        }
        if let Some(old) = old.filter(|o| Some(*o) != f) {
            cx.host.release(old);
        }
        Ok(())
    }

    /// `requestFlush(fn)`: `fn` called once at the end of this frame's update round (asked again before then: the
    /// newest, still once; asked while it runs: the next frame's).
    pub fn ui_request_flush(&self, cx: &mut CallCx<'_>, f: CallbackId) -> ApiResult<()> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        self.ui_made(main, &id);
        let old = {
            let mut g = self.ui.borrow_mut();
            g.ui_of(&id).0.flush.replace(f)
        };
        cx.host.keep(f);
        if let Some(old) = old.filter(|o| *o != f) {
            cx.host.release(old);
        }
        Ok(())
    }

    /// A mod's UI given back (its stop): its arena, its mounts, what other mods' slots showed of it.
    pub fn ui_gone(&self, id: &ModId) {
        let mut g = self.ui.borrow_mut();
        if g.mods.remove(id).is_some() {
            g.dirty = true;
        }
    }

    /// Something of the UI changed outside its mods' commits (the player moved a HUD root): a new snapshot at the
    /// frame's end.
    pub(crate) fn ui_changed(&self) {
        self.ui.borrow_mut().dirty = true;
    }

    /// A mod's HUD roots as the Mods tab's HUD page lists them (`shared.rs`): each one's key ([`hud_keys`]), its title
    /// (a Hud's `title`), and the mod's own region for it.
    pub(crate) fn ui_hud_roots(&self, id: &ModId) -> Vec<(String, Option<String>, u8)> {
        let g = self.ui.borrow();
        let Some(u) = g.mods.get(id) else { return Vec::new() };
        hud_keys(u)
            .into_iter()
            .map(|(k, key)| {
                let m = u.mounts[k].as_ref().expect("a mount hud_keys listed");
                let n = u.node(m.node);
                let el = n.ty == Element::Hud;
                let title = if el { n.props.str(S::Title).map(|t| t.to_string()) } else { None };
                let region = m
                    .region
                    .or_else(|| (el && n.props.has(P::Region)).then_some(n.props.region))
                    .unwrap_or(snapshot::REGION_TOP_LEFT);
                (key, title.filter(|t| !t.is_empty()), region)
            })
            .collect()
    }

    /// The nodes of a mod's UI that are live now (`inspect()`'s), and its ops since it was made.
    #[must_use]
    pub fn ui_numbers(&self, id: &ModId) -> (usize, i64) {
        self.ui.borrow().mods.get(id).map_or((0, 0), |u| (u.live, u.cost.ops))
    }

    /// Whether a mod has a window open (a pointer capture applies while it has one).
    #[must_use]
    pub fn ui_window_open(&self, id: &ModId) -> bool {
        self.ui.borrow().mods.get(id).is_some_and(ModUi::window_open)
    }

    /// The last snapshot built (tests, and a host that reads it again).
    #[must_use]
    pub fn ui_snapshot(&self) -> Option<Arc<Snapshot>> {
        self.ui.borrow().last.clone()
    }

    /// Before the `frame` event: the events the renderer posted since the last frame, each mod's to its `onEvents`,
    /// in load order, in the order they came. A window the player closed is hidden at once (no event of its nodes
    /// after its close); a debug page opened is opened; a Canvas's pointer moves are cut to a frame's last.
    #[allow(clippy::too_many_lines)]
    pub fn ui_frame_begin(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        let Some(sink) = self.hosts().ui else { return };
        let mut taken = sink.take_events();
        let dropped = sink.dropped();
        {
            let mut g = self.ui.borrow_mut();
            if dropped != g.told_dropped {
                host_sys::log::warn(&format!(
                    "script runtime: the mods' UI dropped {} events (more than {EVENTS} in a frame)",
                    dropped.wrapping_sub(g.told_dropped)
                ));
                g.told_dropped = dropped;
            }
        }
        if taken.is_empty() {
            return;
        }
        {
            let mut g = self.ui.borrow_mut();
            let UiService { mods, counters, dirty, .. } = &mut *g;
            for e in &mut taken {
                let Some(u) = mods.values_mut().find(|u| u.serial == e.mod_serial) else { continue };
                let k = u.find(e.node).map(|i| u.root_of(i)).and_then(|r| u.node(r).mount);
                let mt = k.and_then(|k| u.mounts[k].as_mut());
                if e.kind == event::OCCLUDED {
                    // (the host's own: a World root behind the scene, or out; never the mod's)
                    if let Some(m) = mt.filter(|m| m.surface == Surf::World) {
                        m.occluded = e.a != 0.0;
                    }
                    e.kind = 0;
                    continue;
                }
                if e.kind == event::OPEN {
                    // (the player opened a debug page: open from the next snapshot; on anything else, not an event)
                    match mt.filter(|m| m.surface == Surf::Debug) {
                        Some(m) if m.closed => {
                            m.closed = false;
                            counters.open_serial += 1;
                            m.opened = counters.open_serial;
                            *dirty = true;
                        }
                        _ => e.kind = 0,
                    }
                    continue;
                }
                let Some(m) = mt.filter(|m| matches!(m.surface, Surf::Window | Surf::Debug)) else { continue };
                if e.kind == event::CLOSE {
                    if m.closed {
                        e.kind = 0; // (closed already: one notice)
                    }
                    m.closed = true;
                    *dirty = true;
                } else if m.closed && e.kind != event::LAYOUT {
                    e.kind = 0; // (from a window closed by then: dropped)
                }
            }
        }
        // a Canvas's pointer moves: only the last of a frame for each node (a down, up or leave between keeps it)
        for i in 0..taken.len() {
            if taken[i].kind != event::POINTER || taken[i].text.as_deref() != Some("move") {
                continue;
            }
            if let Some(j) = (i + 1..taken.len()).find(|&j| {
                taken[j].kind == event::POINTER
                    && taken[j].mod_serial == taken[i].mod_serial
                    && taken[j].node == taken[i].node
            }) && taken[j].text.as_deref() == Some("move")
            {
                taken[i].kind = 0;
            }
        }
        // a native mod's (no onEvents): kept for it to take at its frame, at most EVENTS
        {
            let mut g = self.ui.borrow_mut();
            for u in g.mods.values_mut().filter(|u| u.on_events.is_none()) {
                for e in taken.iter().filter(|e| e.mod_serial == u.serial && e.kind != 0) {
                    if u.native_events.len() < EVENTS {
                        u.native_events.push(e.clone());
                    }
                }
            }
        }
        // each mod's events, in load order
        let order = self.load_order.borrow().clone();
        let calls: Vec<(ModId, CallbackId, Vec<Value>)> = {
            let g = self.ui.borrow();
            order
                .iter()
                .filter_map(|id| {
                    let u = g.mods.get(id)?;
                    let cb = u.on_events?;
                    let list: Vec<Value> =
                        taken.iter().filter(|e| e.mod_serial == u.serial && e.kind != 0).map(event_value).collect();
                    (!list.is_empty()).then(|| (id.clone(), cb, list))
                })
                .collect()
        };
        for (id, cb, list) in calls {
            scripts.call_kept(main, self, &id, cb, &[Value::List(list)], "longshot/ui events");
        }
    }

    /// After the together step: each mod's `requestFlush` function once, in load order; one asked during it is the
    /// next frame's. A mod's first flush may run [`FIRST_FLUSH_NS`], not counted in its frame.
    pub fn ui_update_end(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        let order = self.load_order.borrow().clone();
        for id in order {
            let (cb, first) = {
                let mut g = self.ui.borrow_mut();
                let Some(u) = g.mods.get_mut(&id) else { continue };
                let Some(cb) = u.flush.take() else { continue };
                let first = !u.flushed;
                u.flushed = true;
                u.flush_ns = 0;
                u.flush_ops = 0;
                u.flush_bytes = 0;
                (cb, first)
            };
            let t0 = host_sys::time::now_ns();
            if first {
                scripts.call_kept_long(main, self, &id, cb, &[], "longshot/ui flush", FIRST_FLUSH_NS);
            } else {
                scripts.call_kept(main, self, &id, cb, &[], "longshot/ui flush");
            }
            scripts.release_callback(&id, cb);
            let took = host_sys::time::now_ns() - t0;
            if first && took > FIRST_FLUSH_SAID_NS {
                let g = self.ui.borrow();
                if let Some(u) = g.mods.get(&id) {
                    #[allow(clippy::cast_precision_loss)]
                    host_sys::log::info(&format!(
                        "script runtime: {id}: its first UI render took {:.1} ms: {:.1} ms applying {} ops ({} bytes), \
                         the rest its script and the reconciler's",
                        took as f64 / 1e6,
                        u.flush_ns as f64 / 1e6,
                        u.flush_ops,
                        u.flush_bytes
                    ));
                }
            }
        }
    }

    /// At the frame's end: the images taken, the game's HUD followed, the World roots placed, and a new snapshot when
    /// anything changed, handed to the host's sink.
    pub fn ui_frame_end(&mut self, main: &MainThread) {
        if self.ui.borrow().mods.is_empty() && !self.ui.borrow().dirty {
            return;
        }
        // (the images decoded or failed since: shown from this snapshot)
        let disk = std::sync::Arc::clone(&self.disk);
        let icons = self.hosts().icons;
        let ids: Vec<ModId> = self.ui.borrow().mods.keys().cloned().collect();
        for id in &ids {
            let root = self.mod_root(id);
            let captured = |src: &str| self.capture_pixels(id, src);
            let from = images::Sources { root: root.as_ref(), disk: &disk, icons: icons.as_ref(), captured: &captured };
            let mut g = self.ui.borrow_mut();
            let changed = g.mods.get_mut(id).is_some_and(|u| u.images.frame(id.as_str(), &from));
            g.dirty |= changed;
        }
        // (the game hid or showed its HUD: the HUD roots that follow it; read only while one follows it)
        let follows = self
            .ui
            .borrow()
            .mods
            .values()
            .any(|u| u.mounts.iter().flatten().any(|m| m.surface == Surf::Hud && !m.shown_alone));
        let hidden = follows && !self.hud_shown();
        {
            let mut g = self.ui.borrow_mut();
            if hidden != g.hud_hidden {
                g.hud_hidden = hidden;
                g.dirty = true;
            }
        }
        // (a mod's grants changed: its mounts drawn or not from this snapshot)
        let moved = self.world_resolve(main);
        let dirty = self.ui.borrow().dirty;
        if !dirty && !moved {
            return;
        }
        let snap = Arc::new(self.ui_build(dirty));
        self.ui.borrow_mut().last = Some(Arc::clone(&snap));
        if let Some(sink) = self.hosts().ui {
            sink.publish(snap);
        }
    }

    /// Each running mod's World roots placed for this frame: its point (`at`, an actor's position this frame, plus
    /// its offset) through the view the game recorded. `true` when any is shown otherwise than in the last snapshot.
    #[allow(clippy::cast_possible_truncation)]
    fn world_resolve(&self, main: &MainThread) -> bool {
        let mut changed = false;
        let (mut roots, mut shown, mut behind, mut off, mut distant, mut gone, mut no_view, mut occluded) =
            (0, 0, 0, 0, 0, 0, 0, 0);
        let mut g = self.ui.borrow_mut();
        for u in g.mods.values_mut() {
            for k in 0..u.mounts.len() {
                let Some(m) = &u.mounts[k] else { continue };
                if m.surface != Surf::World {
                    continue;
                }
                let n = u.node(m.node);
                let p = &n.props;
                let el = n.ty == Element::World;
                let at = m.world.at.or_else(|| el.then_some(p.at)).unwrap_or_default();
                let offset =
                    m.world.offset.or_else(|| (el && p.has(P::Offset)).then_some(p.offset)).unwrap_or([0.0; 3]);
                let far = m
                    .world
                    .max_distance
                    .or_else(|| (el && p.has(P::MaxDistance)).then_some(p.max_distance))
                    .unwrap_or(WORLD_DISTANCE);
                let fade =
                    m.world.fade.or_else(|| (el && p.has(P::Fade)).then_some(p.fade)).unwrap_or(far * WORLD_FADE_SHARE);
                let metres = if el && p.has(P::Metres) { p.metres } else { 0.0 };
                let w = match at {
                    WorldAt::Point(w) => Some(w),
                    WorldAt::Actor { id, generation } => {
                        oot::actors::find(main, oot::actors::Handle { id, generation })
                            .and_then(|a| a.pos)
                            .map(|p| [f64::from(p[0]), f64::from(p[1]), f64::from(p[2])])
                    }
                    WorldAt::None => None,
                };
                roots += 1;
                let mut placed = tree::Placed::default();
                match w {
                    None => gone += 1,
                    Some(w) => {
                        let point = [w[0] + offset[0], w[1] + offset[1], w[2] + offset[2]];
                        match self.project(point) {
                            None => no_view += 1,
                            Some(pr) if !pr.in_front => behind += 1,
                            Some(pr) if !(pr.fx >= -0.1 && pr.fx <= 1.1 && pr.fy >= -0.1 && pr.fy <= 1.2) => off += 1,
                            Some(pr) if pr.distance > f64::from(far) => distant += 1,
                            Some(pr) => {
                                let alpha = if fade > 0.0 {
                                    ((f64::from(far) - pr.distance) / f64::from(fade)).min(1.0) as f32
                                } else {
                                    1.0
                                };
                                if alpha > 0.004 {
                                    placed = tree::Placed {
                                        fx: pr.fx as f32,
                                        fy: pr.fy as f32,
                                        depth: pr.depth as f32,
                                        alpha,
                                        metres_px: if metres > 0.0 {
                                            (f64::from(metres) * pr.px_per_metre) as f32
                                        } else {
                                            0.0
                                        },
                                        point: [point[0] as f32, point[1] as f32, point[2] as f32],
                                        visible: true,
                                    };
                                    if m.occluded {
                                        occluded += 1;
                                    } else {
                                        shown += 1;
                                    }
                                } else {
                                    distant += 1;
                                }
                            }
                        }
                    }
                }
                let was = m.placed;
                if was.visible != placed.visible
                    || (placed.fx - was.fx).abs() > 1e-5
                    || (placed.fy - was.fy).abs() > 1e-5
                    || (placed.alpha - was.alpha).abs() > 0.004
                    || (placed.depth - was.depth).abs() > 0.01
                    || (placed.metres_px - was.metres_px).abs() > 0.25
                {
                    changed = true;
                }
                if let Some(m) = &mut u.mounts[k] {
                    m.placed = placed;
                }
            }
        }
        if roots > 0 {
            let now = host_sys::time::now_ns();
            if g.world_log_next == 0 || now >= g.world_log_next {
                g.world_log_next = (now + WORLD_LOG_NS).max(1);
                host_sys::log::info(&format!(
                    "mods: world: {roots} roots, {shown} visible; hidden: {behind} behind, {off} off screen, {distant} far, \
                     {gone} gone, {no_view} no view, {occluded} occluded"
                ));
            }
        } else {
            g.world_log_next = 0;
        }
        changed
    }

    /// Whether the last snapshot built left out every root mod `id` mounted into a slot, though the slot's owner has a
    /// UI: no tree of the owner holds the slot now (the menu shows another tab than its Mods tab, whose body is the slot
    /// `system/mods-tab` fills). Such a mod need not build what it draws there. False when it cannot be told: no
    /// snapshot built yet, an owner with no UI, a filler shown.
    pub(crate) fn ui_slot_hidden(&self, id: &ModId) -> bool {
        self.ui.borrow().slot_hidden.contains(id)
    }

    /// One snapshot of every running mod's UI, composed (`layout_changed`: its trees, props or mounts changed, else
    /// only World points moved).
    fn ui_build(&self, layout_changed: bool) -> Snapshot {
        let mut order = self.load_order.borrow().clone();
        // (the engine's own trees, after the mods': no mod's, never in the load order)
        order.extend(self.ui.borrow().mods.keys().filter(|id| is_engine(id)).cloned());
        // (the player's places for the mods' HUD roots: the Mods tab's HUD page, shared.rs)
        let with_hud: Vec<ModId> = {
            let g = self.ui.borrow();
            order
                .iter()
                .filter(|id| g.mods.get(*id).is_some_and(|u| u.mounts.iter().flatten().any(|m| m.surface == Surf::Hud)))
                .cloned()
                .collect()
        };
        let places: HashMap<ModId, Arc<BTreeMap<String, HudPlace>>> =
            with_hud.into_iter().map(|id| (id.clone(), self.hud_layout(&id))).collect();
        let mut g = self.ui.borrow_mut();
        g.dirty = false;
        if layout_changed {
            g.layout_serial += 1;
        }
        g.snap_serial += 1;
        g.snapshots += 1;
        let hud_hidden = g.hud_hidden;
        let mut b = Build {
            places,
            uis: &g.mods,
            snap: Snapshot { serial: g.snap_serial, layout: g.layout_serial, ..Snapshot::default() },
            index: HashMap::new(),
            grants: HashMap::new(),
            images: HashMap::new(),
            emitted: HashSet::new(),
            emitting: HashSet::new(),
            filled: HashSet::new(),
            deep: false,
            order: Vec::new(),
        };
        // the mods in load order: the running ones with a UI
        let named: Vec<(ModId, String)> = order
            .iter()
            .filter(|id| b.uis.contains_key(*id))
            .map(|id| {
                let name = self.manifest(id.as_str()).map(|m| m.name.clone()).filter(|n| !n.is_empty());
                (id.clone(), name.unwrap_or_else(|| id.to_string()))
            })
            .collect();
        for (id, name) in &named {
            let same = named.iter().any(|(o, n)| o != id && n == name && *name != id.as_str());
            let shown = if same { format!("{name} ({id})") } else { name.clone() };
            let ix = u16::try_from(b.snap.mods.len()).unwrap_or(u16::MAX);
            b.snap.mods.push(ModEntry { serial: b.uis[id].serial, id: Arc::from(id.as_str()), name: Arc::from(shown) });
            b.index.insert(id.clone(), ix);
            let grants = if is_engine(id) {
                UiGrants { hud: false, window: false, settings: true, world: false }
            } else {
                self.ui_grants(id)
            };
            b.grants.insert(id.clone(), grants);
            b.order.push(id.clone());
        }
        for kind in [Surf::World, Surf::Hud, Surf::Window, Surf::Settings, Surf::Debug] {
            b.surfaces_of(kind, hud_hidden);
        }
        if b.deep && !g.told_deep {
            host_sys::log::warn(&format!(
                "script runtime: the mods' UI, composed through slots, is deeper than {DEPTH}: the deeper part is not shown"
            ));
        }
        let deep = b.deep;
        let hidden: HashSet<ModId> = b
            .order
            .iter()
            .filter(|id| !b.filled.contains(*id))
            .filter(|id| {
                b.uis[*id].mounts.iter().flatten().any(|m| {
                    m.surface == Surf::Slot
                        && !m.closed
                        && m.owner.as_deref().is_some_and(|o| b.index.keys().any(|k| k.as_str() == o))
                })
            })
            .cloned()
            .collect();
        let mut snap = b.snap;
        g.slot_hidden = hidden;
        // (the thumbnails asked of the picture, until the renderer answers: longshot/capture)
        snap.captures = self.capture_asks();
        g.told_deep |= deep;
        snap
    }
}

/// A mod's HUD roots in the order mounted, each with its key: a `<Hud id>`'s id, else `#` and its place among them
/// (`#1` the first). The player's places on the Mods tab's HUD page go by it.
fn hud_keys(u: &ModUi) -> Vec<(usize, String)> {
    let mut ms: Vec<(u64, usize)> = u
        .mounts
        .iter()
        .enumerate()
        .filter_map(|(k, m)| m.as_ref().filter(|m| m.surface == Surf::Hud).map(|m| (m.order, k)))
        .collect();
    ms.sort_unstable();
    ms.into_iter()
        .enumerate()
        .map(|(place, (_, k))| {
            let n = u.node(u.mounts[k].as_ref().expect("listed above").node);
            let id = (n.ty == Element::Hud).then(|| n.props.str(S::Id)).flatten();
            (k, id.map_or_else(|| format!("#{}", place + 1), ToString::to_string))
        })
        .collect()
}

/// One event as the reconciler gets it: `[nodeId, eventName, payload]`.
fn event_value(e: &UiEvent) -> Value {
    let payload = match e.value_kind {
        value::NUMBER => Value::Number(e.a),
        value::BOOL => Value::Bool(e.a != 0.0),
        value::TEXT => Value::String(e.text.clone().unwrap_or_default()),
        value::SIZE => Value::Record(vec![("width".into(), Value::Number(e.a)), ("height".into(), Value::Number(e.b))]),
        value::POINT => Value::Record(vec![("x".into(), Value::Number(e.a)), ("y".into(), Value::Number(e.b))]),
        value::POINTER => Value::Record(vec![
            ("x".into(), Value::Number(e.a)),
            ("y".into(), Value::Number(e.b)),
            ("kind".into(), Value::String(e.text.clone().unwrap_or_default())),
        ]),
        _ => Value::Null,
    };
    Value::List(vec![Value::Int(i64::from(e.node)), Value::String(event_name(e.kind).into()), payload])
}

/// A snapshot being built.
struct Build<'a> {
    uis: &'a BTreeMap<ModId, ModUi>,
    /// Each mod's HUD layout, the player's (a mod with a HUD root).
    places: HashMap<ModId, Arc<BTreeMap<String, HudPlace>>>,
    snap: Snapshot,
    /// Each mod's index in the snapshot's mods.
    index: HashMap<ModId, u16>,
    grants: HashMap<ModId, UiGrants>,
    /// Each image's index in the snapshot's images, by its id.
    images: HashMap<u32, i32>,
    /// The nodes emitted (a slot's filler is emitted once).
    emitted: HashSet<(u16, usize)>,
    /// The mounts being emitted (a slot inside one that it would fill is not filled again).
    emitting: HashSet<(u16, usize)>,
    /// The mods a root of which filled a slot.
    filled: HashSet<ModId>,
    deep: bool,
    order: Vec<ModId>,
}

impl Build<'_> {
    fn image(&mut self, u: &ModUi, id: u32) -> i32 {
        if let Some(&at) = self.images.get(&id) {
            return at;
        }
        let Some(view) = u.images.view(id) else { return -1 };
        let at = i32::try_from(self.snap.images.len()).unwrap_or(-1);
        self.snap.images.push(view);
        self.images.insert(id, at);
        at
    }

    /// Node `i` of mod `mid`'s tree, and its subtree, into the snapshot under `parent`: its index, or `None` when it
    /// is not shown.
    fn emit(&mut self, mid: &ModId, i: usize, parent: i32, depth: usize) -> Option<i32> {
        if depth > DEPTH {
            self.deep = true;
            return None;
        }
        let uis = self.uis;
        let u = &uis[mid];
        let mix = self.index[mid];
        let n = u.node(i);
        let p = &n.props;
        let at = i32::try_from(self.snap.nodes.len()).ok()?;
        let mut out = SnapNode {
            id: n.id,
            ty: n.ty as u8,
            owner: mix,
            parent,
            first: -1,
            next: -1,
            look: p.look,
            label: p.str(S::Label).cloned(),
            title: p.str(S::Title).cloned(),
            placeholder: p.str(S::Placeholder).cloned(),
            help: p.str(S::Help).cloned(),
            unit: p.str(S::Unit).cloned(),
            focus_key: p.str(S::FocusKey).cloned(),
            key: p.str(S::Key).cloned(),
            src: p.str(S::Src).cloned(),
            options: Arc::clone(&p.options),
            image: -1,
            ..SnapNode::default()
        };
        if n.slot.is_some() {
            out.look.flags |= flag::SLOT;
        }
        match n.ty {
            Element::Text => out.text = Some(Arc::clone(&n.text)),
            Element::TextInput | Element::Keybind => {
                out.text = Some(p.str(S::Value).cloned().unwrap_or_else(|| Arc::from("")))
            }
            _ => {}
        }
        if let Some(img) = p.image {
            out.image = self.image(u, img);
        }
        if let Some(d) = &n.draw {
            for &img in &d.images {
                self.image(u, img);
            }
            out.draw = Some(Arc::clone(d));
        }
        self.snap.nodes.push(out);
        self.emitted.insert((mix, i));
        let mut prev: Option<i32> = None;
        let mut link = |s: &mut Snapshot, k: i32| {
            match prev {
                None => s.nodes[at as usize].first = k,
                Some(pv) => s.nodes[pv as usize].next = k,
            }
            prev = Some(k);
        };
        for c in u.children(i) {
            if let Some(k) = self.emit(mid, c, at, depth + 1) {
                link(&mut self.snap, k);
            }
        }
        if n.ty == Element::ModPage
            && let Some(of) = p.str(S::Key).cloned()
            && self.grants.get(mid).is_some_and(|g| g.allows(Surf::Settings))
        {
            // (another mod's settings page in its place: that mod's mounted SettingsPage root, its nodes its own)
            let fid = ModId::new(Arc::clone(&of));
            if fid != *mid
                && let (Some(f), Some(&fix)) = (uis.get(&fid), self.index.get(&fid))
            {
                let page = f
                    .mounts
                    .iter()
                    .enumerate()
                    .filter_map(|(k, m)| m.as_ref().map(|m| (k, m)))
                    .find(|(_, m)| m.surface == Surf::Settings && !m.closed)
                    .map(|(k, m)| (k, m.node));
                if let Some((k, node)) = page
                    && !self.emitting.contains(&(fix, k))
                    && !self.emitted.contains(&(fix, node))
                {
                    self.emitting.insert((fix, k));
                    let got = self.emit(&fid, node, at, depth + 1);
                    self.emitting.remove(&(fix, k));
                    if let Some(k) = got {
                        link(&mut self.snap, k);
                    }
                }
            }
        }
        if let Some(slot) = n.slot.clone() {
            // the roots other mods (or this one) mounted into it: the mods in load order, each in the order mounted
            for fid in self.order.clone() {
                let f = &uis[&fid];
                let fix = self.index[&fid];
                let grants = self.grants[&fid];
                let mut fills: Vec<(u64, usize, usize)> = f
                    .mounts
                    .iter()
                    .enumerate()
                    .filter_map(|(k, m)| m.as_ref().map(|m| (k, m)))
                    .filter(|(_, m)| {
                        m.surface == Surf::Slot
                            && !m.closed
                            && grants.allows(Surf::Slot)
                            && m.owner.as_deref() == Some(mid.as_str())
                            && m.slot.as_deref() == Some(&*slot)
                    })
                    .map(|(k, m)| (m.order, k, m.node))
                    .collect();
                fills.sort_unstable();
                for (_, k, node) in fills {
                    if self.emitting.contains(&(fix, k)) || self.emitted.contains(&(fix, node)) {
                        continue;
                    }
                    self.emitting.insert((fix, k));
                    let got = self.emit(&fid, node, at, depth + 1);
                    self.emitting.remove(&(fix, k));
                    if let Some(k) = got {
                        link(&mut self.snap, k);
                        self.filled.insert(fid.clone());
                    }
                }
            }
        }
        Some(at)
    }

    /// Every mod's mounts of `kind`, in load order, each mod's in the order mounted.
    #[allow(clippy::cast_sign_loss)]
    fn surfaces_of(&mut self, kind: Surf, hud_hidden: bool) {
        let uis = self.uis;
        for mid in self.order.clone() {
            let u = &uis[&mid];
            let mix = self.index[&mid];
            let grants = self.grants[&mid];
            let mut ms: Vec<(u64, usize)> = u
                .mounts
                .iter()
                .enumerate()
                .filter_map(|(k, m)| m.as_ref().filter(|m| m.surface == kind).map(|m| (m.order, k)))
                .collect();
            ms.sort_unstable();
            let keys = if kind == Surf::Hud { hud_keys(u) } else { Vec::new() };
            for (_, k) in ms {
                let m = u.mounts[k].clone().expect("listed above");
                if (m.closed && kind != Surf::Debug) || !grants.allows(kind) {
                    continue;
                }
                // (a HUD root the player moved or hid on the Mods tab's HUD page)
                let place = keys
                    .iter()
                    .find(|(at, _)| *at == k)
                    .and_then(|(_, key)| self.places.get(&mid).and_then(|p| p.get(key)).copied())
                    .unwrap_or_default();
                if place.hidden {
                    continue;
                }
                if kind == Surf::Hud && hud_hidden && !m.shown_alone {
                    continue; // (hideWithGame: with the game's)
                }
                // (a closed debug page: listed, for the Mods tab's Debug line and its key, with nothing of its tree)
                let mut root = -1;
                if !m.closed {
                    self.emitting.insert((mix, k));
                    let r = self.emit(&mid, m.node, -1, 1);
                    self.emitting.remove(&(mix, k));
                    match r {
                        Some(r) => root = r,
                        None => continue,
                    }
                }
                let n = u.node(m.node);
                let p = Arc::clone(&n.props);
                let ty = n.ty;
                let mut s = Surface {
                    kind: kind.kind(),
                    owner: mix,
                    root,
                    focus: m.focus,
                    opened: m.opened,
                    node: n.id,
                    ..Surface::default()
                };
                match kind {
                    Surf::Hud => {
                        let el = ty == Element::Hud;
                        s.region = m
                            .region
                            .or_else(|| (el && p.has(P::Region)).then_some(p.region))
                            .unwrap_or(snapshot::REGION_TOP_LEFT);
                        s.region = place.region.unwrap_or(s.region);
                        s.anchor = m
                            .anchor
                            .or_else(|| (el && p.has(P::Anchor)).then_some(p.anchor))
                            .unwrap_or(snapshot::align::DEFAULT);
                        s.margin = m.margin.or_else(|| (el && p.has(P::Margin)).then_some(p.margin)).unwrap_or(32.0);
                    }
                    Surf::World => {
                        let el = ty == Element::World;
                        let pl = m.placed;
                        (s.fx, s.fy, s.depth, s.alpha, s.visible, s.metres_px, s.point) =
                            (pl.fx, pl.fy, pl.depth, pl.alpha, pl.visible, pl.metres_px, pl.point);
                        s.billboard = el && p.billboard;
                        s.metres = if el && p.has(P::Metres) { p.metres } else { 0.0 };
                        s.occlude = m
                            .world
                            .occlude
                            .or_else(|| (el && p.has(P::Occlude)).then_some(p.occlude))
                            .unwrap_or(occlude::HIDE);
                    }
                    Surf::Window => {
                        let el = ty == Element::Window;
                        s.title =
                            Some(m.title.clone().or_else(|| p.str(S::Title).cloned()).unwrap_or_else(|| Arc::from("")));
                        s.key = m.key.clone();
                        if el {
                            s.placed = (if p.has(P::X) { snapshot::placed::X } else { 0 })
                                | (if p.has(P::Y) { snapshot::placed::Y } else { 0 });
                            (s.x, s.y, s.resizable, s.fullscreen) = (p.x, p.y, p.resizable, p.fullscreen);
                        }
                        if s.fullscreen && root >= 0 {
                            // (a fullscreen window's width and height props unused: the renderer lays it out at the screen's)
                            self.snap.nodes[root as usize].look.flags &= !(flag::HAS_WIDTH | flag::HAS_HEIGHT);
                        }
                    }
                    Surf::Debug => {
                        // (open: a fullscreen window with the focus, its title the DebugPage's)
                        s.title = Some(p.str(S::Title).cloned().unwrap_or_else(|| Arc::from("")));
                        s.key = Some(Arc::from(snapshot::DEBUG_KEY));
                        s.fullscreen = true;
                        s.focus = true;
                        if root >= 0 {
                            self.snap.nodes[root as usize].look.flags &= !(flag::HAS_WIDTH | flag::HAS_HEIGHT);
                        }
                    }
                    Surf::Settings | Surf::Slot => {}
                }
                self.snap.surfaces.push(s);
            }
        }
    }
}

/// The prefix of an engine tree's id: no mod's id has it (a mod's is `owner/name`).
pub const ENGINE_PREFIX: &str = "engine:";

/// Whether `id` names an engine tree, not a mod.
#[must_use]
pub fn is_engine(id: &ModId) -> bool {
    id.as_str().starts_with(ENGINE_PREFIX)
}

impl crate::services::ModApi<'_> {
    /// The renderer's events for the mod's own nodes since it last took them, in the order they came: a native mod's
    /// way to hear its UI, as a script's `onEvents` (at most [`EVENTS`] wait; none for a mod with no UI).
    pub fn ui_take_events(&mut self) -> Vec<UiEvent> {
        let id = self.id.clone();
        self.services
            .ui
            .borrow_mut()
            .mods
            .get_mut(&id)
            .map(|u| std::mem::take(&mut u.native_events))
            .unwrap_or_default()
    }

    /// A batch of `longshot/ui` ops (JSON text, as `commit` takes it) applied to the mod's own tree, checked against
    /// its grants exactly as a script's is: `Err` (an `ArgumentError` saying which op and why) when it was refused,
    /// nothing changed.
    pub fn ui_commit(&mut self, ops: &str) -> ApiResult<()> {
        let grants = UiGrants {
            hud: self.has_permission("ui.hud"),
            window: self.has_permission("ui.window"),
            settings: self.has_permission("ui.settings"),
            world: self.has_permission("gfx.world"),
        };
        let (main, id) = (self.main, self.id.clone());
        match self.services.ui_commit_text(main, &id, grants, ops) {
            Ok(_) => Ok(()),
            Err(why) => {
                host_sys::log::warn(&format!("mod runtime: {id}: longshot/ui commit refused: {why}"));
                Err(ApiError::argument(format!("longshot/ui commit: {why}")))
            }
        }
    }
}

#[cfg(test)]
mod tests;
