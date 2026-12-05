//! The event flows as they run: each action and query step the game takes (`longshot/game`'s `flowStep`), and the
//! event playing now (`eventStarted`, `eventEnded`). Read-only.
//!
//! **The runner.** The game runs its event flows with NintendoWare's evfl library: `FlowchartContext::ProcessContext`
//! (`f_81248840` in e0f3ccfa) steps each work item of a context. For a query (a switch event) it finds the actor's
//! query by name, calls it, and matches the answer against the event's cases; for an action it finds the actor's action
//! by name and calls it with a done handler. Two sites sit in that loop: `flows.query`, just after the query returned
//! (`w0` the answer), and `flows.action`, just before the action's lookup (its name in `x8`). At both `x19` is the
//! context, `x21` the event (a `ResEvent`) and `x25` the work item, whose first word is the flowchart's binding (its
//! first word the `ResFlowchart`). The layouts are the bfevfl file's, relocated in memory (`content::evfl`).
//!
//! **Each step** is copied on the game's thread (its names and parameters, bounded) into a queue the API takes from once
//! a frame, only while a mod listens: the sites are off otherwise. An action the actor has no handler for is skipped
//! by the game; it is still told here, since the site is before the lookup.
//!
//! **The event playing** is EventMgr's (`state.eventMgr`, as [`crate::state::event`] reads it); its flowchart context
//! is at +0x3d8 of that event, where the event's start (`f_80da38d0`, its only caller of `FlowchartContext::Start`)
//! hands it over. The context's flowchart and entry point are its +0x88 and +0x8c.

use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Mutex, PoisonError};

use game_sites::{Handler, SiteCx, SiteId, chain};

use crate::locations::Location;
use crate::mem;

/// The query step's site.
pub const SITE_QUERY: &str = "flows.query";
/// The action step's site.
pub const SITE_ACTION: &str = "flows.action";

/// Steps kept between two takes, at most (more are counted in [`dropped`], not kept).
pub const KEPT_MAX: usize = 256;
/// A name's bytes, at most (the game's are far shorter).
const NAME_MAX: usize = 255;
/// A step's parameters, at most.
const PARAMS_MAX: usize = 64;
/// An array parameter's items, at most.
const ARRAY_MAX: usize = 16;

// ---- the game's layouts (bfevfl, relocated: every offset a pointer is a pointer)
/// The context's flowchart bindings (0x30 each; the first word the `ResFlowchart`).
const CTX_FLOWCHARTS: u64 = 0x28;
/// The context's flowchart and entry point, two i32.
const CTX_FLOWCHART: u64 = 0x88;
const CTX_ENTRY: u64 = 0x8c;
const BINDING_SIZE: u64 = 0x30;
/// In EventMgr's event, its flowchart context is inline, but where depends on the event's kind (+0x13c8 in the title's,
/// +0x1398 in a save's load, +0x2828 in the boot's): it is found by the word at its +0x48, which points back to it,
/// within this range. Some events' contexts have no names yet when they start: their first step names them instead.
const CTX_SELF: u64 = 0x48;
const EVENT_CONTEXT_FROM: u64 = 0x1000;
const EVENT_CONTEXT_TO: u64 = 0x3000;
/// `ResFlowchart`: its name, actors (0x38 each), entry points' names (a `ResDic`).
const FC_NAME: u64 = 0x20;
const FC_ACTORS: u64 = 0x28;
const FC_ENTRY_NAMES: u64 = 0x38;
const ACTOR_SIZE: u64 = 0x38;
const ACTOR_NAME: u64 = 0x00;
const ACTOR_SUB_NAME: u64 = 0x08;
const ACTOR_ACTIONS: u64 = 0x18;
const ACTOR_QUERIES: u64 = 0x20;
/// `ResEvent`: its name, type, actor, action or query, parameters.
const EV_NAME: u64 = 0x00;
const EV_ACTOR: u64 = 0x0c;
const EV_VERB: u64 = 0x0e;
const EV_PARAMS: u64 = 0x10;

/// What kind of step.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// An action: the actor does something.
    Action,
    /// A query: the actor is asked, and the flow branches on the answer.
    Query,
}

/// One of a step's parameters.
#[derive(Debug, Clone, PartialEq)]
pub enum Param {
    /// A whole number.
    Int(i32),
    /// A yes or no.
    Bool(bool),
    /// A number.
    Float(f32),
    /// A text.
    Text(String),
    /// Whole numbers.
    Ints(Vec<i32>),
    /// Yes or no, each.
    Bools(Vec<bool>),
    /// Numbers (a position is three).
    Floats(Vec<f32>),
    /// A kind this reader does not read.
    Other(u8),
}

/// A step the game took.
#[derive(Debug, Clone, PartialEq)]
pub struct Step {
    /// The flowchart the step is in (a subflow's own).
    pub flow: String,
    /// The event's name in its flowchart (`Event12`).
    pub event: String,
    /// Action or query.
    pub kind: Kind,
    /// The actor's name (`Player_Event`).
    pub actor: String,
    /// The actor's sub name, often empty.
    pub actor_sub: String,
    /// The action's or query's name (`EventPlayerWait`).
    pub name: String,
    /// Its parameters by name, in the file's order.
    pub params: Vec<(String, Param)>,
    /// A query's answer (the case the flow takes when one matches), `None` for an action.
    pub answer: Option<i32>,
}

/// The event playing: its flowchart and entry point, as its context started it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Playing {
    /// The event (EventMgr's pointer to it): another value is another event.
    pub id: u64,
    /// Its flowchart's name, empty when it cannot be read.
    pub flow: String,
    /// Its entry point's name, empty when it cannot be read.
    pub entry: String,
}

static WATCH_ON: AtomicBool = AtomicBool::new(false);
static KEPT: Mutex<Vec<Step>> = Mutex::new(Vec::new());
static DROPPED: AtomicU32 = AtomicU32::new(0);
/// The first step was logged (the log line names the thread the flows run on).
static FIRST_SEEN: AtomicBool = AtomicBool::new(false);

/// Whether the steps are kept (a mod listens).
#[must_use]
pub fn watch_on() -> bool {
    WATCH_ON.load(Ordering::Acquire)
}

/// Keeps the steps (`true`: the sites on) or not (off, and what was kept dropped).
pub fn watch(on: bool) {
    if WATCH_ON.swap(on, Ordering::AcqRel) == on {
        return;
    }
    if !on {
        KEPT.lock().unwrap_or_else(PoisonError::into_inner).clear();
    }
    for (site, f) in [(SITE_QUERY, on_query as fn(&mut SiteCx<'_, '_>) -> i32), (SITE_ACTION, on_action)] {
        let Some(id) = SiteId::by_name(site) else { continue };
        if let Err(e) = chain::set_owner(id, on.then_some(Handler::Fn(f))) {
            host_sys::log::warn(&format!("flows: {site}: {e}"));
        }
    }
}

/// Whether both sites are in this build.
#[must_use]
pub fn available() -> bool {
    SiteId::by_name(SITE_QUERY).is_some() && SiteId::by_name(SITE_ACTION).is_some()
}

/// The steps since the last take, oldest first.
#[must_use]
pub fn take() -> Vec<Step> {
    core::mem::take(&mut *KEPT.lock().unwrap_or_else(PoisonError::into_inner))
}

/// Steps not kept since the start (more than [`KEPT_MAX`] between two takes).
#[must_use]
pub fn dropped() -> u32 {
    DROPPED.load(Ordering::Relaxed)
}

fn keep(s: Step) {
    if !FIRST_SEEN.swap(true, Ordering::Relaxed) {
        host_sys::log::info(&format!("flows: first step seen here: {}/{} {}", s.flow, s.event, s.name));
    }
    let mut kept = KEPT.lock().unwrap_or_else(PoisonError::into_inner);
    if kept.len() < KEPT_MAX {
        kept.push(s);
    } else {
        DROPPED.fetch_add(1, Ordering::Relaxed);
    }
}

/// `flows.query` (just after the query returned): `x19` the context, `x21` the event, `x25` the work item, `w0` the
/// answer.
pub(crate) fn on_query(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let (work, event, answer) = (g.x(25), g.x(21), g.w(0) as i32);
    if WATCH_ON.load(Ordering::Acquire)
        && let Some(s) = step(work, event, Kind::Query, Some(answer))
    {
        keep(s);
    }
    0
}

/// `flows.action` (just before the action's lookup): `x19` the context, `x21` the event, `x25` the work item.
pub(crate) fn on_action(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let (work, event) = (g.x(25), g.x(21));
    if WATCH_ON.load(Ordering::Acquire)
        && let Some(s) = step(work, event, Kind::Action, None)
    {
        keep(s);
    }
    0
}

/// A step read from its work item and event; `None` when its flowchart or actor cannot be read.
#[must_use]
pub fn step(work: u64, event: u64, kind: Kind, answer: Option<i32>) -> Option<Step> {
    let binding = mem::read_ptr(work, 0)?;
    let fc = mem::read_ptr(binding, 0)?;
    let actor_index = u64::from(mem::read::<u16>(event, EV_ACTOR)?);
    let verb = u64::from(mem::read::<u16>(event, EV_VERB)?);
    let actor = mem::read_ptr(fc, FC_ACTORS)? + actor_index * ACTOR_SIZE;
    let verbs = mem::read_ptr(actor, if kind == Kind::Action { ACTOR_ACTIONS } else { ACTOR_QUERIES })?;
    Some(Step {
        flow: text_at(fc, FC_NAME),
        event: text_at(event, EV_NAME),
        kind,
        actor: text_at(actor, ACTOR_NAME),
        actor_sub: text_at(actor, ACTOR_SUB_NAME),
        name: text_at(verbs, verb * 8),
        params: mem::read_ptr(event, EV_PARAMS).map(params).unwrap_or_default(),
        answer,
    })
}

/// The event EventMgr plays now, `None` when none (or no EventMgr).
#[must_use]
pub fn playing() -> Option<Playing> {
    #[cfg(any(test, feature = "fake"))]
    if let Some(p) = FAKE_PLAYING.lock().unwrap_or_else(PoisonError::into_inner).clone() {
        return Some(p);
    }
    // (as `state::event` reads it: the location holds the holder, the holder EventMgr)
    let holder = mem::read_ptr(Location::state_eventMgr.addr(), 0)?;
    let mgr = mem::read_ptr(holder, 0)?;
    let id = crate::layout::state::EVENTMGR_EVENT.read(mgr).filter(|&e| e != 0)?;
    let names = event_context(id).and_then(names_at);
    let (flow, entry) = names.unwrap_or_default();
    Some(Playing { id, flow, entry })
}

/// The flowchart context inline in EventMgr's event `id`, kept for the event once found (one scan an event).
fn event_context(id: u64) -> Option<u64> {
    static FOUND: Mutex<(u64, u64)> = Mutex::new((0, 0));
    let mut found = FOUND.lock().unwrap_or_else(PoisonError::into_inner);
    if found.0 == id {
        return Some(found.1);
    }
    let ctx = (EVENT_CONTEXT_FROM..EVENT_CONTEXT_TO).step_by(8).map(|off| id + off).find(|&ctx| {
        mem::read::<u64>(ctx, CTX_SELF) == Some(ctx) && names_at(ctx).is_some_and(|(f, _)| !f.is_empty())
    })?;
    *found = (id, ctx);
    Some(ctx)
}

/// The flowchart's and entry point's names a flowchart context runs.
fn names_at(ctx: u64) -> Option<(String, String)> {
    let index = u64::try_from(mem::read::<i32>(ctx, CTX_FLOWCHART)?).ok()?;
    let entry = u64::try_from(mem::read::<i32>(ctx, CTX_ENTRY)?).ok()?;
    let fc = mem::read_ptr(mem::read_ptr(ctx, CTX_FLOWCHARTS)? + index * BINDING_SIZE, 0)?;
    let dic = mem::read_ptr(fc, FC_ENTRY_NAMES)?;
    // (a dictionary's entry 0 is its root; the names are 1 to n, in the entry points' order)
    Some((text_at(fc, FC_NAME), text_at(dic, 8 + 16 * (entry + 1) + 8)))
}

/// The text a pointer at `base + off` points to (a bfevfl string: its length, a u16, then its bytes), empty when it
/// cannot be read.
fn text_at(base: u64, off: u64) -> String {
    mem::read_ptr(base, off).map(text).unwrap_or_default()
}

/// A bfevfl string at `at`: a u16 length, then the bytes (at most [`NAME_MAX`] read).
fn text(at: u64) -> String {
    let Some(n) = mem::read::<u16>(at, 0) else { return String::new() };
    let mut b = vec![0u8; usize::from(n).min(NAME_MAX)];
    if !mem::read_bytes(at, 2, &mut b) {
        return String::new();
    }
    String::from_utf8_lossy(&b).into_owned()
}

/// An event's parameters (a container: type 1, its count at +2, its names' dictionary at +8, its items' pointers from
/// +16): by name, in the file's order.
fn params(container: u64) -> Vec<(String, Param)> {
    if mem::read::<u8>(container, 0) != Some(1) {
        return Vec::new();
    }
    let n = u64::from(mem::read::<u16>(container, 2).unwrap_or(0)).min(PARAMS_MAX as u64);
    let Some(dic) = mem::read_ptr(container, 8) else { return Vec::new() };
    let mut out = Vec::new();
    for i in 1..=n {
        // (the dictionary's entry i names the item i - 1: Nintendo's lookup finds a name at its own entry)
        let name = text_at(dic, 8 + 16 * i + 8);
        let Some(item) = mem::read_ptr(container, 16 + 8 * (i - 1)) else { continue };
        out.push((name, param(item)));
    }
    out
}

/// One parameter: its type is its first byte, its value (or an array's count at +2 and its items) from +16.
fn param(item: u64) -> Param {
    let kind = mem::read::<u8>(item, 0).unwrap_or(0xff);
    let count = || u64::from(mem::read::<u16>(item, 2).unwrap_or(0)).min(ARRAY_MAX as u64);
    match kind {
        2 => Param::Int(mem::read::<i32>(item, 16).unwrap_or(0)),
        3 => Param::Bool(mem::read::<u32>(item, 16).unwrap_or(0) != 0),
        4 => Param::Float(mem::read::<f32>(item, 16).unwrap_or(0.0)),
        5 => Param::Text(text_at(item, 16)),
        7 => Param::Ints((0..count()).map(|k| mem::read::<i32>(item, 16 + 4 * k).unwrap_or(0)).collect()),
        8 => Param::Bools((0..count()).map(|k| mem::read::<u32>(item, 16 + 4 * k).unwrap_or(0) != 0).collect()),
        9 => Param::Floats((0..count()).map(|k| mem::read::<f32>(item, 16 + 4 * k).unwrap_or(0.0)).collect()),
        k => Param::Other(k),
    }
}

/// The event a fake game plays (the feature `fake`: `Longshot.exe mod test`'s game has no EventMgr).
#[cfg(any(test, feature = "fake"))]
static FAKE_PLAYING: Mutex<Option<Playing>> = Mutex::new(None);

/// A step as the sites tell it, from a fake game (the feature `fake`): kept while a mod listens.
#[cfg(any(test, feature = "fake"))]
pub fn fake_step(s: Step) {
    if watch_on() {
        keep(s);
    }
}

/// The event a fake game plays now (the feature `fake`; `None`: none): what [`playing`] answers.
#[cfg(any(test, feature = "fake"))]
pub fn fake_play(p: Option<Playing>) {
    *FAKE_PLAYING.lock().unwrap_or_else(PoisonError::into_inner) = p;
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const BASE: u64 = 0x9000_0000;

    /// A bfevfl string (its u16 length, its bytes) at `at`.
    fn text_put(at: u64, s: &str) {
        fake::write(at, &(s.len() as u16).to_le_bytes());
        fake::write(at + 2, s.as_bytes());
    }

    /// A `ResDic` at `at` whose entries 1 to n name `names` (each a string put at `strings` + 0x40 a name).
    fn dic_put(at: u64, strings: u64, names: &[&str]) {
        for (i, n) in names.iter().enumerate() {
            let s = strings + 0x40 * i as u64;
            text_put(s, n);
            fake::write_u64(at + 8 + 16 * (i as u64 + 1) + 8, s);
        }
    }

    /// A flowchart with one actor (`Player_Event`, its actions `EventPlayerWait`, its queries
    /// `EventQueryCheckPlayerState`), and an event of it with three parameters; the work item pointing at it.
    /// Returns the work item and the event.
    fn flowchart() -> (u64, u64) {
        fake::reset();
        fake::map(BASE, 0x10000);
        let (work, binding, fc, actor, event) = (BASE, BASE + 0x100, BASE + 0x200, BASE + 0x300, BASE + 0x400);
        let (actions, queries, params, dic) = (BASE + 0x500, BASE + 0x540, BASE + 0x600, BASE + 0x700);
        let (items, strings) = (BASE + 0x800, BASE + 0x2000);
        fake::write_u64(work, binding);
        fake::write_u64(binding, fc);
        text_put(strings, "DefaultBootEvent");
        fake::write_u64(fc + FC_NAME, strings);
        fake::write_u64(fc + FC_ACTORS, actor - ACTOR_SIZE); // (the actor is the second)
        text_put(strings + 0x40, "Player_Event");
        fake::write_u64(actor + ACTOR_NAME, strings + 0x40);
        text_put(strings + 0x80, "");
        fake::write_u64(actor + ACTOR_SUB_NAME, strings + 0x80);
        fake::write_u64(actor + ACTOR_ACTIONS, actions);
        fake::write_u64(actor + ACTOR_QUERIES, queries);
        text_put(strings + 0xc0, "EventPlayerWait");
        fake::write_u64(actions + 8, strings + 0xc0); // (the action is the second)
        text_put(strings + 0x100, "EventQueryCheckPlayerState");
        fake::write_u64(queries, strings + 0x100);
        text_put(strings + 0x140, "Event12");
        fake::write_u64(event + EV_NAME, strings + 0x140);
        fake::write(event + EV_ACTOR, &1u16.to_le_bytes());
        fake::write(event + EV_VERB, &1u16.to_le_bytes());
        fake::write_u64(event + EV_PARAMS, params);
        // (parameters: IsWaitEnd true, State 3, Pos [1, 2.5, -3])
        fake::write(params, &[1, 0]);
        fake::write(params + 2, &3u16.to_le_bytes());
        fake::write_u64(params + 8, dic);
        dic_put(dic, strings + 0x400, &["IsWaitEnd", "State", "Pos"]);
        let (b, i, f) = (items, items + 0x40, items + 0x80);
        fake::write(b, &[3]);
        fake::write_u32(b + 16, 1);
        fake::write(i, &[2]);
        fake::write_u32(i + 16, 3);
        fake::write(f, &[9]);
        fake::write(f + 2, &3u16.to_le_bytes());
        for (k, v) in [1.0f32, 2.5, -3.0].iter().enumerate() {
            fake::write(f + 16 + 4 * k as u64, &v.to_le_bytes());
        }
        for (k, item) in [b, i, f].iter().enumerate() {
            fake::write_u64(params + 16 + 8 * k as u64, *item);
        }
        (work, event)
    }

    #[test]
    fn the_events_context_is_found_by_its_self_pointer_wherever_it_is() {
        let _ = flowchart();
        let (fc, bindings, names, id) = (BASE + 0x200, BASE + 0x100, BASE + 0x3800, BASE + 0x4000);
        fake::write_u64(fc + FC_ENTRY_NAMES, names);
        dic_put(names, BASE + 0x3000, &["Title_Loop", "DefaultBootEvent"]);
        // (a word pointing 0x48 back, but no context there: passed over)
        fake::write_u64(id + 0x1100 + CTX_SELF, id + 0x1100);
        let ctx = id + 0x1398;
        fake::write_u64(ctx + CTX_SELF, ctx);
        fake::write_u64(ctx + CTX_FLOWCHARTS, bindings);
        fake::write_u32(ctx + CTX_FLOWCHART, 0);
        fake::write_u32(ctx + CTX_ENTRY, 1);
        assert_eq!(event_context(id), Some(ctx));
        assert_eq!(names_at(ctx), Some(("DefaultBootEvent".to_owned(), "DefaultBootEvent".to_owned())));
        // (another event, its context elsewhere)
        let other = id + 0x2000;
        fake::write_u64(other + 0x13c8 + CTX_SELF, other + 0x13c8);
        fake::write_u64(other + 0x13c8 + CTX_FLOWCHARTS, bindings);
        assert_eq!(event_context(other), Some(other + 0x13c8));
        assert_eq!(event_context(BASE + 0x8000), None);
    }

    #[test]
    fn a_step_reads_its_flowchart_actor_name_and_parameters() {
        let (work, event) = flowchart();
        let s = step(work, event, Kind::Action, None).expect("read");
        assert_eq!(s.flow, "DefaultBootEvent");
        assert_eq!(s.event, "Event12");
        assert_eq!((s.actor.as_str(), s.actor_sub.as_str(), s.name.as_str()), ("Player_Event", "", "EventPlayerWait"));
        assert_eq!(
            s.params,
            [
                ("IsWaitEnd".to_owned(), Param::Bool(true)),
                ("State".to_owned(), Param::Int(3)),
                ("Pos".to_owned(), Param::Floats(vec![1.0, 2.5, -3.0])),
            ]
        );
        // (a query names its query from the actor's queries)
        fake::write(event + EV_VERB, &0u16.to_le_bytes());
        let q = step(work, event, Kind::Query, Some(1)).expect("read");
        assert_eq!((q.name.as_str(), q.answer), ("EventQueryCheckPlayerState", Some(1)));
        // (a work item that points nowhere: nothing)
        assert_eq!(step(BASE + 0xf000, event, Kind::Action, None), None);
    }

    #[test]
    fn steps_are_kept_while_watched_and_bounded() {
        let (work, event) = flowchart();
        let s = step(work, event, Kind::Action, None).unwrap();
        let before = dropped();
        fake_step(s.clone());
        assert!(take().is_empty(), "not watched: not kept");
        WATCH_ON.store(true, Ordering::Release);
        for _ in 0..KEPT_MAX + 3 {
            fake_step(s.clone());
        }
        assert_eq!(take().len(), KEPT_MAX);
        assert_eq!(dropped() - before, 3);
        assert!(take().is_empty(), "taken");
        WATCH_ON.store(false, Ordering::Release);
    }

    #[test]
    fn the_fake_games_event_is_the_one_playing() {
        fake_play(Some(Playing { id: 7, flow: "Dm".to_owned(), entry: "Start".to_owned() }));
        assert_eq!(playing().map(|p| (p.id, p.flow)), Some((7, "Dm".to_owned())));
        fake_play(None);
        assert_eq!(playing(), None);
    }
}
