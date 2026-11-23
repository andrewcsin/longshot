//! A play session's plumbing: the opening skip, the save trace and the Transition autosave, whether a map loads, and
//! when Link's update last ran.
//!
//! (The C's `host/hos_main.c`: `hos_oot_opening`, `hos_oot_trace_save`, `hos_oot_loading`, `hos_oot_player_seen`,
//! `hos_oot_player_seen_ns`, `hos_oot_is_player`; and their engine callbacks of `host/oot_sites.c`.)
//!
//! # The new-game opening (build e0f3ccfa)
//!
//! `Sequence/Opening.module.ainb` asks for the events `Opening_Introduction` and `Opening_LoadingKokiriForest`
//! (`SeqOneShotRequestEvent`, `f_80d9a820`: the event's name is the pointer at the request's arg + 6800, the site
//! opening.request). `Opening_Introduction`'s flowchart writes the state on both of its paths: the clock at 6:00,
//! Meet_DekuTree's challenge Step01, the forest terrain pin, then an EventTransition to the timeline `Dm_Kokiri_0030`.
//! Its own skip query (`IsEventSkipedMostRecent`, `f_80de6cb0`, the site opening.skipQuery) then takes the short
//! edge: Navi warped to the position that edge names, the in-game music, Navi's talked flag, the camera handed back,
//! and an autosave. `Opening_LoadingKokiriForest`'s flowchart plays the timeline `Dm_Kokiri_0000` and then waits until
//! the forest's map has loaded. Neither timeline writes save data. Meet_DekuTree is a later flow, not one of these.
//!
//! With Skip opening on, the request is still sent, so the flowchart applies that short edge. The two timelines are
//! not started: `f_83b5bfb0` is their only starter (the EventTransition at `0x80eaba00`, the site opening.timeline).
//! Leaving bit 0 of the timeline player's `+0xf25` clear makes that caller take its own exit, which finishes the
//! action node, instead of the exit that leaves the timeline running. The skip query is answered yes only while one
//! of these two requests is the latest, so the short edge runs and a title demo that asks the same query does not.
//! The cutscene's frame counter is not moved. The arm drops at the request of any other event, and once Link updates
//! with no event playing (the opening has let him go): later events keep their own skip.
//!
//! The mods' skipped events ([`crate::skips`]) answer at the same sites first.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicBool, AtomicI64, Ordering};
use std::sync::{Mutex, PoisonError};

use game_sites::SiteCx;
use guest::GuestCtx;
use host_sys::log;

use crate::flags::GameData;
use crate::layout::session as layout;
use crate::mem;

// ---- the knobs longshot-game sets from the game's settings ----

/// Gameplay's Skip opening (the C's `HOS_OPT_SKIP_OPENING`, 52). Off by default: the new-game story plays.
static SKIP_OPENING: AtomicBool = AtomicBool::new(false);
/// Gameplay's Transition autosave (the C's `HOS_OPT_TRANSITION_AUTOSAVE`, 59). On by default: the game's own
/// autosave as Link crosses between maps, as shipped.
static TRANSITION_AUTOSAVE: AtomicBool = AtomicBool::new(true);

/// Sets Skip opening (default off). Off at once drops a skip already armed.
pub fn set_skip_opening(on: bool) {
    SKIP_OPENING.store(on, Ordering::Relaxed);
}

/// Whether Skip opening is on.
#[must_use]
pub fn skip_opening() -> bool {
    SKIP_OPENING.load(Ordering::Relaxed)
}

/// Sets Transition autosave (default on). Off, the save manager's requests of the Transition autosave are dropped.
pub fn set_transition_autosave(on: bool) {
    TRANSITION_AUTOSAVE.store(on, Ordering::Relaxed);
}

/// Whether Transition autosave is on.
#[must_use]
pub fn transition_autosave() -> bool {
    TRANSITION_AUTOSAVE.load(Ordering::Relaxed)
}

// ---- the opening skip ----

/// The opening's two events, whose timelines are skipped.
pub const OPENING_EVENTS: [&str; 2] = ["Opening_Introduction", "Opening_LoadingKokiriForest"];
/// The two timelines the opening's events start.
pub const OPENING_TIMELINES: [&str; 2] = ["Dm_Kokiri_0000", "Dm_Kokiri_0030"];

/// The opening skip's state: whether one of the opening's requests is the latest (armed), and the last one logged.
#[derive(Debug, Default)]
pub struct Opening {
    armed: bool,
    logged: String,
}

impl Opening {
    /// A skip not armed.
    #[must_use]
    pub const fn new() -> Self {
        Self { armed: false, logged: String::new() }
    }

    /// Whether the skip is armed: the latest event asked for is one of the opening's.
    #[must_use]
    pub fn armed(&self) -> bool {
        self.armed
    }

    /// opening.request: an event asked for (x1 the request's arg). The request always goes on. `skip` is Skip
    /// opening's setting.
    pub fn request(&mut self, g: &GuestCtx<'_>, skip: bool) {
        if !skip {
            self.armed = false;
            return;
        }
        let arg = g.x(1);
        let name = if arg == 0 { String::new() } else { read_name(layout::REQUEST_NAME.read_ptr(arg).unwrap_or(0)) };
        if OPENING_EVENTS.contains(&name.as_str()) {
            self.armed = true;
            if self.logged != name {
                log::info(&format!("opening skip: {name} request sent"));
                self.logged = name;
            }
        } else if !name.is_empty() {
            // (a different event, Meet_DekuTree included, is not skipped and drops the arm)
            self.armed = false;
            self.logged.clear();
        }
    }

    /// opening.timeline: a timeline about to start (x0 the timeline player, x1 a pointer to its name, as the
    /// EventTransition passes it). `true`: leave it unstarted.
    pub fn timeline(&mut self, g: &GuestCtx<'_>, skip: bool) -> bool {
        if !skip {
            self.armed = false;
            return false;
        }
        let at = g.x(1);
        let name = if at == 0 { String::new() } else { read_name(mem::read_ptr(at, 0).unwrap_or(0)) };
        if !self.armed || !OPENING_TIMELINES.contains(&name.as_str()) {
            return false;
        }
        let player = g.x(0);
        if player != 0
            && let Some(hold) = layout::PLAYER_HOLD.read(player)
        {
            // (a byte the game's own threads do not write at this moment: the timeline is not started yet)
            let _ = layout::PLAYER_HOLD.write(player, hold & !layout::PLAYER_HOLD_BIT);
        }
        true
    }

    /// opening.skipQuery: whether the latest event was skipped. `true`: answered, x0 set to yes.
    pub fn skip_query(&mut self, g: &mut GuestCtx<'_>, skip: bool) -> bool {
        if !skip {
            self.armed = false;
            return false;
        }
        if !self.armed {
            return false;
        }
        g.set_x(0, 1);
        true
    }

    /// Link updated with no event playing: the opening has let him go, the arm drops (later events keep their own
    /// skip).
    pub fn released(&mut self) {
        self.armed = false;
        self.logged.clear();
    }
}

/// An event's or timeline's name at `p`, at most [`layout::NAME_MAX`] bytes, up to its NUL or the first byte that
/// cannot be read; "" for null.
fn read_name(p: u64) -> String {
    if p == 0 {
        return String::new();
    }
    let mut out = Vec::new();
    for i in 0..layout::NAME_MAX as u64 {
        match mem::read::<u8>(p, i) {
            Some(0) | None => break,
            Some(b) => out.push(b),
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// The opening's state (the sites run on the game's threads, one at a time in practice; the C kept plain statics).
static OPENING: Mutex<Opening> = Mutex::new(Opening::new());
/// Whether the opening skip may hold anything to drop: Link's every update reads this one word, not the lock.
static OPENING_HELD: AtomicBool = AtomicBool::new(false);

fn opening() -> std::sync::MutexGuard<'static, Opening> {
    OPENING.lock().unwrap_or_else(PoisonError::into_inner)
}

/// opening.request's part of the opening skip (`hos_oot_opening(c, 0)`).
pub fn opening_request(g: &GuestCtx<'_>) {
    let mut o = opening();
    o.request(g, skip_opening());
    OPENING_HELD.store(o.armed || !o.logged.is_empty(), Ordering::Relaxed);
}

/// opening.timeline's part (`hos_oot_opening(c, 1)`): `true` leaves the timeline unstarted.
pub fn opening_timeline(g: &GuestCtx<'_>) -> bool {
    opening().timeline(g, skip_opening())
}

/// opening.skipQuery's part (`hos_oot_opening(c, 2)`): `true` answered it (x0 set).
pub fn opening_skip_query(g: &mut GuestCtx<'_>) -> bool {
    opening().skip_query(g, skip_opening())
}

/// Link updated and no event plays (`hos_oot_opening(c, 3)`): the arm dropped.
pub fn opening_released() {
    if OPENING_HELD.swap(false, Ordering::Relaxed) {
        opening().released();
    }
}

/// opening.request (entry): the mods' skips, then Skip opening, observe the request; the function goes on.
pub(crate) fn on_opening_request(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    let _ = crate::skips::site(g, crate::skips::SiteMode::Request);
    opening_request(g);
    0
}

/// opening.timeline (entry, can return): non-zero leaves the timeline unstarted (a mod's skip first).
pub(crate) fn on_opening_timeline(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    if crate::skips::site(g, crate::skips::SiteMode::Timeline) == Some(true) {
        return 1;
    }
    i32::from(opening_timeline(g))
}

/// opening.skipQuery (entry, can return): non-zero answers the query (x0 set by the mods' skips or Skip opening).
pub(crate) fn on_opening_skip_query(cx: &mut SiteCx<'_, '_>) -> i32 {
    let g = cx.guest();
    if crate::skips::site(g, crate::skips::SiteMode::SkipQuery) == Some(true) {
        return 1;
    }
    i32::from(opening_skip_query(g))
}

// ---- the save requests ----

/// Whether `HOS_OOT_TRACE_SAVES` is on: each save request logged, read once.
fn trace_saves() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| host_sys::paths::switch("HOS_OOT_TRACE_SAVES").is_some_and(|v| switch_on(&v)))
}

/// A switch's value read as the switches' one rule (`env_on`): "", "0", "false", "off" or "no" (any case, spaces
/// around it not counted) is off; anything else on.
#[must_use]
pub fn switch_on(value: &str) -> bool {
    let v = value.trim_matches([' ', '\t']).to_ascii_lowercase();
    !matches!(v.as_str(), "" | "0" | "false" | "off" | "no")
}

/// Whether a save request is the Transition autosave's, which the setting may drop: asked through the save manager's
/// queueing call (`caller`, the site's LR) from one of the transition's sites (`parent`, kept on the stack) with its
/// reason (w1), and mode 0 (w2).
#[must_use]
pub fn is_transition_autosave(caller: u64, parent: u64, reason: u32, mode: u32) -> bool {
    caller == layout::SAVE_QUEUE_CALLER && mode == 0 && layout::TRANSITION_SITES.contains(&(parent, reason))
}

/// Who is told of a save request that goes on, beside the item service and the game watch: the script mods'
/// storage (`modstore_note(MODSTORE_REQUEST, -1)`), set once by the API. Any thread; it must be cheap.
static SAVE_LISTENER: OnceLock<fn()> = OnceLock::new();

/// Sets who is told of each save request that goes on (the API's storage); `false` when one was set already.
pub fn set_save_listener(f: fn()) -> bool {
    SAVE_LISTENER.set(f).is_ok()
}

/// save.request (`hos_oot_trace_save`): a save request before the save manager queues it, traced, and dropped when it
/// is the Transition autosave and that is off (`true`: dropped, x0 = 0). One that goes on is told to the item service,
/// the game watch and the API's storage.
pub fn trace_save(g: &mut GuestCtx<'_>) -> bool {
    let caller = g.lr();
    let parent =
        if caller == layout::SAVE_QUEUE_CALLER { layout::SAVE_PARENT.read(g.sp()).unwrap_or(0) } else { 0 };
    let trace = trace_saves();
    if trace {
        log::info(&format!(
            "save trace: reason={} mode={} caller={caller:#x} request_site={:#x}",
            g.w(1),
            g.w(2),
            if parent != 0 { parent } else { caller }
        ));
    }
    if is_transition_autosave(caller, parent, g.w(1), g.w(2)) && !transition_autosave() {
        if trace {
            log::info("save trace: transition autosave suppressed");
        }
        g.set_x(0, 0);
        return true;
    }
    // (the game's save moment: the script mods' storage, the item service's grants given before it are in this save,
    // and longshot/game's saveWriting at the next frame)
    if let Some(f) = SAVE_LISTENER.get() {
        f();
    }
    crate::items::note_save();
    crate::watch::note_save();
    false
}

/// save.request (entry, can return): non-zero drops the request (x0 = 0 set by [`trace_save`]).
pub(crate) fn on_save_request(cx: &mut SiteCx<'_, '_>) -> i32 {
    i32::from(trace_save(cx.guest()))
}

// ---- loading, and Link seen ----

/// Whether the game is loading a map (`hos_oot_loading`): GameDataMgr's `Sequence_IsLoadingBanc`; `false` before
/// GameDataMgr is made or without the flag. Any thread: one byte of the game's, read.
#[must_use]
pub fn loading() -> bool {
    GameData::current().and_then(|m| m.bool(layout::SEQ_IS_LOADING_BANC)) == Some(true)
}

/// Link's update counts as now for this long after it ran.
pub const PLAYER_SEEN_NS: i64 = 250_000_000;

/// When Link's update last ran (the host's clock), 0 never.
static PLAYER_SEEN: AtomicI64 = AtomicI64::new(0);

/// Link's update ran now (from the player's update: [`crate::debug::player_update`]).
pub fn note_player_seen() {
    PLAYER_SEEN.store(host_sys::time::now_ns(), Ordering::Release);
}

/// When Link's update last ran (`hos_oot_player_seen_ns`, the Discord status's), `None` never.
#[must_use]
pub fn player_seen_ns() -> Option<i64> {
    let t = PLAYER_SEEN.load(Ordering::Acquire);
    (t != 0).then_some(t)
}

/// Whether Link's update ran within [`PLAYER_SEEN_NS`] (`hos_oot_player_seen`: Skip title's wait for play, the
/// flight's double jump).
#[must_use]
pub fn player_seen() -> bool {
    player_seen_ns().is_some_and(|t| host_sys::time::now_ns() - t < PLAYER_SEEN_NS)
}

/// Whether the record at `actor` is Link's (`hos_oot_is_player`): the player's vtable, which other actors share, and
/// a resource named "Player".
#[must_use]
pub fn is_player(actor: u64) -> bool {
    if mem::read::<u64>(actor, 0) != Some(layout::PLAYER_VTABLE) {
        return false;
    }
    let Some(resource) = layout::PLAYER_RESOURCE.read_ptr(actor) else { return false };
    layout::RESOURCE_NAME_HEAD.read(resource) == Some(layout::RESOURCE_NAME_HEAD_IS)
        && layout::RESOURCE_NAME_TAIL.read(resource) == Some(layout::RESOURCE_NAME_TAIL_IS)
        && layout::RESOURCE_NAME_END.read(resource) == Some(0)
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const MEM: u64 = 0x8000_0000;

    fn put_name(at: u64, name: &str) {
        let mut b = name.as_bytes().to_vec();
        b.push(0);
        fake::write(at, &b);
    }

    #[test]
    fn the_opening_skip_arms_on_its_requests_and_skips_its_timelines() {
        fake::reset();
        fake::map(MEM, 0x4000);
        let arg = MEM;
        let name = MEM + 0x2000;
        let timeline_name = MEM + 0x2100;
        let timeline_ptr = MEM + 0x2200;
        let player = MEM + 0x3000;
        fake::write_u64(arg + layout::REQUEST_NAME.offset(), name);
        put_name(name, "Opening_Introduction");
        fake::write(player + layout::PLAYER_HOLD.offset(), &[0x03]);
        put_name(timeline_name, "Dm_Kokiri_0030");
        fake::write_u64(timeline_ptr, timeline_name);

        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        let mut o = Opening::new();
        g.set_x(1, arg);
        o.request(&g, true);
        assert!(o.armed());
        assert!(fake::log_lines().iter().any(|(_, l)| l == "opening skip: Opening_Introduction request sent"));

        g.set_x(0, player);
        g.set_x(1, timeline_ptr);
        assert!(o.timeline(&g, true), "the opening's timeline is left unstarted");
        assert_eq!(fake::read(player + layout::PLAYER_HOLD.offset(), 1), [0x02], "bit 0 cleared, the rest kept");

        g.set_x(0, 7);
        assert!(o.skip_query(&mut g, true));
        assert_eq!(g.x(0), 1);

        // (another event drops the arm)
        put_name(name, "Meet_DekuTree");
        g.set_x(1, arg);
        o.request(&g, true);
        assert!(!o.armed());
        g.set_x(0, 0);
        assert!(!o.skip_query(&mut g, true));
        assert_eq!(g.x(0), 0, "a query not armed is not answered");
    }

    #[test]
    fn the_opening_skip_off_drops_the_arm() {
        fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        let mut o = Opening { armed: true, logged: String::new() };
        assert!(!o.skip_query(&mut g, false));
        assert!(!o.armed());
        let mut o = Opening { armed: true, logged: "x".into() };
        o.released();
        assert!(!o.armed() && o.logged.is_empty());
    }

    #[test]
    fn only_the_transition_autosave_is_dropped() {
        assert!(is_transition_autosave(0x80bc_7764, 0x80bc_7710, 6, 0));
        assert!(is_transition_autosave(0x80bc_7764, 0x80bc_7864, 2, 0));
        assert!(is_transition_autosave(0x80bc_7764, 0x832a_9764, 1, 0));
        assert!(!is_transition_autosave(0x80bc_7764, 0x80bc_7710, 2, 0), "another reason from that site");
        assert!(!is_transition_autosave(0x80bc_7764, 0x80bc_7710, 6, 1), "a mode other than 0");
        assert!(!is_transition_autosave(0x8000_0000, 0x80bc_7710, 6, 0), "through another caller");
    }

    #[test]
    fn switches_read_as_env_on() {
        for off in ["", "0", " off ", "FALSE", "No"] {
            assert!(!switch_on(off), "{off:?}");
        }
        for on in ["1", "yes", "anything"] {
            assert!(switch_on(on), "{on:?}");
        }
    }

    #[test]
    fn link_is_the_player_record_named_player() {
        fake::reset();
        fake::map(MEM, 0x1000);
        let actor = MEM;
        let resource = MEM + 0x100;
        fake::write_u64(actor, layout::PLAYER_VTABLE);
        fake::write_u64(actor + layout::PLAYER_RESOURCE.offset(), resource);
        fake::write(resource + layout::RESOURCE_NAME_HEAD.offset(), b"Player\0");
        assert!(is_player(actor));
        fake::write(resource + layout::RESOURCE_NAME_HEAD.offset(), b"Players");
        assert!(!is_player(actor), "a longer name");
        fake::write_u64(actor, 0x1234);
        assert!(!is_player(actor));
    }
}
