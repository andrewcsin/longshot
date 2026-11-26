//! UI2's main thread (game/DESIGN.md, "The mods' UI in Rust"): `longshot/ui/next`'s natives (group `UiNext`), each
//! mod's [`game_ui::shadow::Shadow`] that checks its batches whole, its images through the old channel's decoding
//! (`ui::images::ImageSet`), and the hand-off to the UI thread through the host's [`Ui2Sink`]: the batches kept as
//! [`Msg`]s, the events back to each mod's `onEvents` at its next frame. With no sink (`LONGSHOT_UI2` off) every
//! commit is `NotAvailableError` and nothing here runs a frame.

use std::collections::{BTreeMap, HashMap};
use std::rc::Rc;
use std::sync::Arc;

use game_sites::MainThread;
use game_ui::core::Msg;
use game_ui::events::{Event, Payload};
use game_ui::shadow::{Grants, Shadow};
use game_ui::style::{Computed, Inherited, Resolver, Theme};

use crate::call::{CallCx, ModId};
use crate::error::{ApiError, ApiResult};
use crate::journal::LiveKey;
use crate::script::ScriptHost;
use crate::value::{CallbackId, Value};

use super::Services;
use super::ui::images::{self, ImageSet};
use super::ui::snapshot::image_state;

/// UI2's mods' serials have the top bit set: their events are told apart from the old channel's in the one queue.
pub const SERIAL_BIT: u32 = 0x8000_0000;

/// Where UI2 goes (`longshot-game::ui2`: the UI thread; `mod test`: a [`game_ui::core::Core`] of its own).
pub trait Ui2Sink: Send + Sync {
    /// A message for the UI thread.
    fn send(&self, m: Msg);
    /// The events the UI posted since the last call, and how many it has dropped in all.
    fn take_events(&self) -> (Vec<Event>, u64);
}

/// One mod's UI2.
#[derive(Debug, Default)]
pub struct Ui2Mod {
    /// Its serial (with [`SERIAL_BIT`]).
    pub serial: u32,
    /// Its tree as far as checking a batch needs.
    pub shadow: Shadow,
    /// Its styles, for `measure`.
    styles: Resolver,
    on_events: Option<CallbackId>,
    flush: Option<CallbackId>,
    flushed: bool,
    images: ImageSet,
    /// Its images' srcs and ids, and whether the UI thread has each one's pixels.
    srcs: HashMap<Arc<str>, (u32, bool)>,
    live_key: Option<LiveKey>,
}

/// UI2's state on the main thread.
#[derive(Debug, Default)]
pub struct Ui2Service {
    mods: BTreeMap<ModId, Ui2Mod>,
    next: u32,
    hud_hidden: bool,
    told_dropped: u64,
    measurer: Option<game_ui::text::Measurer>,
}

impl Ui2Service {
    /// A mod's UI2, when it has one (tests).
    #[must_use]
    pub fn mod_ui(&self, id: &ModId) -> Option<&Ui2Mod> {
        self.mods.get(id)
    }
}

fn payload(p: &Payload) -> Value {
    let rec = |a: &str, x: f32, b: &str, y: f32| {
        Value::Record(vec![(a.into(), Value::Number(f64::from(x))), (b.into(), Value::Number(f64::from(y)))])
    };
    match p {
        Payload::None => Value::Null,
        Payload::Number(n) => Value::Number(*n),
        Payload::Bool(b) => Value::Bool(*b),
        Payload::Text(t) => Value::String(t.clone()),
        Payload::Size(w, h) => rec("width", *w, "height", *h),
        Payload::Point(x, y) => rec("x", *x, "y", *y),
        Payload::Pointer(x, y, k) => Value::Record(vec![
            ("x".into(), Value::Number(f64::from(*x))),
            ("y".into(), Value::Number(f64::from(*y))),
            ("kind".into(), Value::String((*k).into())),
        ]),
        Payload::Range(f, l) => {
            Value::Record(vec![("first".into(), Value::Int(i64::from(*f))), ("last".into(), Value::Int(i64::from(*l)))])
        }
    }
}

impl Services {
    fn ui2_sink(&self) -> Option<Arc<dyn Ui2Sink>> {
        self.hosts().ui2
    }

    fn ui2_grants(&self, id: &ModId) -> Grants {
        Grants {
            hud: self.holds(id, "ui.hud"),
            window: self.holds(id, "ui.window"),
            settings: self.holds(id, "ui.settings"),
        }
    }

    fn ui2_made(&self, main: &MainThread, id: &ModId) -> ApiResult<()> {
        if self.ui2_sink().is_none() {
            return Err(ApiError::not_available("longshot/ui/next (UI2 is off: LONGSHOT_UI2)"));
        }
        let made = {
            let mut g = self.ui2.borrow_mut();
            if g.mods.contains_key(id) {
                false
            } else {
                g.next = g.next.wrapping_add(1) & !SERIAL_BIT;
                let serial = SERIAL_BIT | g.next.max(1);
                g.mods.insert(id.clone(), Ui2Mod { serial, ..Ui2Mod::default() });
                true
            }
        };
        if made {
            let owner = id.clone();
            let key = self.live_add(main, id, "its UI2".into(), move |s, _| s.ui2_gone(&owner));
            if let Some(u) = self.ui2.borrow_mut().mods.get_mut(id) {
                u.live_key = Some(key);
            }
        }
        Ok(())
    }

    /// A batch (JSON text) for mod `id`: `Ok(true)` kept and sent to the UI thread, `Ok(false)` refused (a fault, as
    /// the old channel's).
    pub fn ui2_commit(&self, cx: &mut CallCx<'_>, text: &str) -> ApiResult<bool> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        self.ui2_made(main, &id)?;
        let refused = |cx: &mut CallCx<'_>, why: &str| {
            cx.host.fault("longshot/ui/next commit", why);
            Ok(false)
        };
        if text.len() > game_ui::caps::BATCH_BYTES {
            return refused(cx, &format!("a batch is at most {} bytes of JSON", game_ui::caps::BATCH_BYTES));
        }
        let rules = crate::json::Rules {
            depth: 64,
            members: Some(2 * game_ui::caps::OPS),
            max_bytes: Some(game_ui::caps::BATCH_BYTES),
            refuse_duplicate_keys: true,
            strict_numbers: true,
        };
        if let Err(e) = crate::json::check(text.as_bytes(), rules) {
            return refused(cx, &e.to_string());
        }
        let Ok(batch) = serde_json::from_str::<serde_json::Value>(text) else {
            return refused(cx, "the batch is not JSON");
        };
        let grants = self.ui2_grants(&id);
        let (serial, changes) = {
            let mut g = self.ui2.borrow_mut();
            let Some(u) = g.mods.get_mut(&id) else { return Ok(false) };
            match u.shadow.commit(&batch, grants, &|s| images::path_ok(s)) {
                Ok(c) => {
                    for ch in &c {
                        match ch {
                            game_ui::ops::Change::Style(sid, def) => u.styles.define(*sid, Arc::clone(def)),
                            game_ui::ops::Change::Unstyle(sid) => u.styles.undefine(*sid),
                            game_ui::ops::Change::Reset => u.styles.clear(),
                            _ => {}
                        }
                    }
                    (u.serial, c)
                }
                Err(e) => {
                    drop(g);
                    return refused(cx, &e.to_string());
                }
            }
        };
        self.ui2_images_follow(&id);
        let name: Arc<str> =
            self.manifests.borrow().get(&id).map_or_else(|| Arc::from(id.as_str()), |m| Arc::from(m.name.as_str()));
        if let Some(sink) = self.ui2_sink() {
            sink.send(Msg::Batch { mod_serial: serial, name, changes });
        }
        Ok(true)
    }

    /// The images a mod's tree names now: new ones made (decoded at the frame's end), the others let go and the UI
    /// thread told.
    fn ui2_images_follow(&self, id: &ModId) {
        let mut gone = Vec::new();
        let serial;
        {
            let mut g = self.ui2.borrow_mut();
            let Some(u) = g.mods.get_mut(id) else { return };
            serial = u.serial;
            let now = u.shadow.srcs();
            let mut used = std::collections::BTreeSet::new();
            for s in &now {
                if let Some((i, _)) = u.srcs.get(s) {
                    used.insert(*i);
                } else if let Ok(i) = u.images.get(s) {
                    used.insert(i);
                    u.srcs.insert(Arc::clone(s), (i, false));
                }
            }
            u.srcs.retain(|s, (_, sent)| {
                let keep = now.contains(s);
                if !keep && *sent {
                    gone.push(Arc::clone(s));
                }
                keep
            });
            u.images.retain(&used);
        }
        if let Some(sink) = self.ui2_sink() {
            for src in gone {
                sink.send(Msg::ImageGone { mod_serial: serial, src });
            }
        }
    }

    /// `onEvents(fn)`.
    pub fn ui2_on_events(&self, cx: &mut CallCx<'_>, f: Option<CallbackId>) -> ApiResult<()> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        self.ui2_made(main, &id)?;
        let old = self.ui2.borrow_mut().mods.get_mut(&id).and_then(|u| std::mem::replace(&mut u.on_events, f));
        if let Some(cb) = f {
            cx.host.keep(cb);
        }
        if let Some(old) = old.filter(|o| Some(*o) != f) {
            cx.host.release(old);
        }
        Ok(())
    }

    /// `requestFlush(fn)`: `fn` once at the end of this frame's update round.
    pub fn ui2_request_flush(&self, cx: &mut CallCx<'_>, f: CallbackId) -> ApiResult<()> {
        let main = cx.main()?;
        let id = cx.mod_id.clone();
        self.ui2_made(main, &id)?;
        let old = self.ui2.borrow_mut().mods.get_mut(&id).and_then(|u| u.flush.replace(f));
        cx.host.keep(f);
        if let Some(old) = old.filter(|o| *o != f) {
            cx.host.release(old);
        }
        Ok(())
    }

    /// `measure(text, style, def)`: the text's size as UI2 lays it out, in virtual px, on one line unless its style
    /// wraps it at its `size`'s width. `def` (JSON) is the style's definition when no batch has sent it yet.
    pub fn ui2_measure(
        &self,
        cx: &mut CallCx<'_>,
        text: &str,
        style: Option<u32>,
        def: Option<&str>,
    ) -> ApiResult<(f64, f64)> {
        let _ = cx.main()?;
        if text.len() > game_ui::caps::TEXT_BYTES {
            return Err(ApiError::argument(format!("a text is at most {} bytes", game_ui::caps::TEXT_BYTES)));
        }
        let id = cx.mod_id.clone();
        let theme = Theme::default();
        let mut g = self.ui2.borrow_mut();
        let unsent = |s: u32| {
            let d = def.filter(|d| d.len() <= game_ui::caps::STYLE_BYTES)?;
            let v = serde_json::from_str::<serde_json::Value>(d).ok()?;
            let d = game_ui::style::parse_def(&v).ok()?;
            let mut r = Resolver::default();
            r.define(s, Arc::new(d));
            Some(r.resolve(&Arc::from([s]), 0, &theme))
        };
        let computed: Rc<Computed> = match (style, g.mods.get_mut(&id)) {
            (Some(s), Some(u)) if u.styles.has(s) => u.styles.resolve(&Arc::from([s]), 0, &theme),
            (Some(s), _) => unsent(s).unwrap_or_default(),
            _ => Rc::new(Computed::default()),
        };
        let inh = Inherited::root(&theme).child(&computed);
        let ts = game_ui::layout::text_style(&inh, &game_ui::ops::NodeProps::default());
        let width = match computed.layout.size.width.expand() {
            game_ui::taffy::style::ExpandedDimension::Length(w) => Some(w),
            _ => None,
        };
        let m = g.measurer.get_or_insert_with(game_ui::text::Measurer::new);
        let (w, h) = m.measure(text, &ts, width);
        Ok((f64::from(w), f64::from(h)))
    }

    /// A mod's UI2 given back (its stop): the UI thread told.
    pub fn ui2_gone(&self, id: &ModId) {
        let gone = self.ui2.borrow_mut().mods.remove(id);
        if let (Some(u), Some(sink)) = (gone, self.ui2_sink()) {
            sink.send(Msg::Gone(u.serial));
        }
    }

    /// Before the `frame` event: each mod's events of the last frame to its `onEvents`, in load order.
    pub fn ui2_frame_begin(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        let Some(sink) = self.ui2_sink() else { return };
        let (taken, dropped) = sink.take_events();
        {
            let mut g = self.ui2.borrow_mut();
            if dropped != g.told_dropped {
                host_sys::log::warn(&format!(
                    "script runtime: UI2 dropped {} events (more than {} waiting)",
                    dropped.wrapping_sub(g.told_dropped),
                    game_ui::caps::EVENTS
                ));
                g.told_dropped = dropped;
            }
        }
        if taken.is_empty() {
            return;
        }
        let order = self.load_order.borrow().clone();
        let calls: Vec<(ModId, CallbackId, Vec<Value>)> = {
            let g = self.ui2.borrow();
            order
                .iter()
                .filter_map(|id| {
                    let u = g.mods.get(id)?;
                    let cb = u.on_events?;
                    let list: Vec<Value> = taken
                        .iter()
                        .filter(|e| e.mod_serial == u.serial)
                        .map(|e| {
                            Value::List(vec![
                                Value::Int(i64::from(e.node)),
                                Value::String(e.kind.name().into()),
                                payload(&e.payload),
                            ])
                        })
                        .collect();
                    (!list.is_empty()).then(|| (id.clone(), cb, list))
                })
                .collect()
        };
        for (id, cb, list) in calls {
            scripts.call_kept(main, self, &id, cb, &[Value::List(list)], "longshot/ui/next events");
        }
    }

    /// After the together step: each mod's `requestFlush` function once, in load order.
    pub fn ui2_update_end(&mut self, main: &MainThread, scripts: &mut dyn ScriptHost) {
        let order = self.load_order.borrow().clone();
        for id in order {
            let (cb, first) = {
                let mut g = self.ui2.borrow_mut();
                let Some(u) = g.mods.get_mut(&id) else { continue };
                let Some(cb) = u.flush.take() else { continue };
                let first = !u.flushed;
                u.flushed = true;
                (cb, first)
            };
            if first {
                scripts.call_kept_long(main, self, &id, cb, &[], "longshot/ui/next flush", super::ui::FIRST_FLUSH_NS);
            } else {
                scripts.call_kept(main, self, &id, cb, &[], "longshot/ui/next flush");
            }
            scripts.release_callback(&id, cb);
        }
    }

    /// At the frame's end: the images decoded since handed to the UI thread, and the game's HUD followed.
    pub fn ui2_frame_end(&mut self, _main: &MainThread) {
        let Some(sink) = self.ui2_sink() else { return };
        if self.ui2.borrow().mods.is_empty() {
            return;
        }
        let disk = Arc::clone(&self.disk);
        let icons = self.hosts().icons;
        let ids: Vec<ModId> = self.ui2.borrow().mods.keys().cloned().collect();
        for id in &ids {
            let root = self.mod_root(id);
            let captured = |src: &str| self.capture_pixels(id, src);
            let from = images::Sources { root: root.as_ref(), disk: &disk, icons: icons.as_ref(), captured: &captured };
            let mut ready = Vec::new();
            {
                let mut g = self.ui2.borrow_mut();
                let Some(u) = g.mods.get_mut(id) else { continue };
                u.images.frame(id.as_str(), &from);
                for (src, (iid, sent)) in &mut u.srcs {
                    if *sent {
                        continue;
                    }
                    if let Some(v) = u.images.view(*iid)
                        && v.state == image_state::READY
                        && let Some(rgba) = v.rgba
                    {
                        *sent = true;
                        ready.push(Msg::Image {
                            mod_serial: u.serial,
                            src: Arc::clone(src),
                            id: *iid,
                            width: v.w,
                            height: v.h,
                            rgba,
                        });
                    }
                }
            }
            for m in ready {
                sink.send(m);
            }
        }
        let hidden = !self.hud_shown();
        let changed = {
            let mut g = self.ui2.borrow_mut();
            let c = g.hud_hidden != hidden;
            g.hud_hidden = hidden;
            c
        };
        if changed {
            sink.send(Msg::HudHidden(hidden));
        }
    }
}
