//! The mods' rays: a ray against the game's own collision, asked on the main thread at the acquire phase and cast on
//! the physics step's own thread, after its step. The mods' `world.ray` uses it. docs/dev/reference/world.md has what
//! was read of the game, and what a run must still show.
//!
//! Why not on the main thread: the game's query (its executor, `rays.execute`) takes the physics world's reader/writer
//! lock shared, and the physics step holds it exclusively for its whole step while it waits on job batches, which may
//! run on the main thread. A cast from the main thread could wait on a step that waits on the main thread. So the
//! cast is made by the step itself: the sites `physics.stepped` (the end of the step play runs, as it releases the
//! world's lock) and `physics.steppedOther` (after the manager's other, whole step) are where the step ends, with the
//! world stepped and the lock still the stepping thread's own (the lock's read side lets its own writer in, so the
//! executor's shared take does not wait). The world is the one the step just left, and nothing else writes it then.
//!
//! The hand-over is a fixed array of slots, no lock: the main thread writes a slot's ask and makes it asked (a release
//! store); the step takes each asked slot (a compare-and-swap to casting), casts, writes the answer and makes it done;
//! the main thread reads a done slot's answer (an acquire load) and frees it. An asker that gives up ([`cancel`]: its
//! ray waited too long) frees an asked slot at once, or marks a casting one dropped for the step to free. With no ray
//! asked the sites are off: a step costs its flag's load, and while they are on, a step with nothing asked reads one
//! word.
//!
//! The query is built as the game's own ground check (f_80e865e0) builds it on its stack ([`crate::layout::rays`]).
//! Which preset is "the scenery" is a best guess from the read: a run has to confirm it.

use core::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};

use game_sites::chain::{self, Handler};
use game_sites::{MainThread, SiteCx, SiteId};
use guest::GuestCtx;

use crate::call;
use crate::layout::rays as layout;
use crate::locations::Location;
use crate::mem;

/// Rays waiting or being cast at once, every asker's together.
pub const RAYS: usize = 256;

/// The two step sites the rays are cast at.
const SITES: [&str; 2] = ["physics.stepped", "physics.steppedOther"];

/// A ray asked: metres, the game's own axes. A ray hits the scenery only.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Ask {
    /// Its start.
    pub from: [f32; 3],
    /// Its end.
    pub to: [f32; 3],
}

/// A ray's answer.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Answer {
    /// It hit something before its end (`Some(true)`), or not; `None` when it was not cast (the build's query refused
    /// it: read as no world to ask).
    pub hit: Option<bool>,
    /// Where it hit (the ray's end when it hit nothing).
    pub position: [f32; 3],
    /// The surface's direction there (a hit only).
    pub normal: [f32; 3],
    /// Metres from the start to `position`.
    pub distance: f32,
}

/// This build has the query, its filter and the two step sites (the bit of [`features`]).
pub const ON: u32 = 1 << 0;

/// What this build provides (`game_rays_features`): [`ON`], or 0.
#[must_use]
pub fn features() -> u32 {
    let has = Location::rays_execute.func().is_some()
        && Location::rays_filterInit.func().is_some()
        && Location::rays_queryVtable.addr() != 0
        && Location::rays_filterVtableSlot.addr() != 0
        && SITES.iter().all(|s| SiteId::by_name(s).is_some());
    if has { ON } else { 0 }
}

// ---- the cast ----

/// Writes a number into the query: `None` when it may not be written.
fn put<T: mem::Scalar>(q: u64, off: u64, v: T) -> Option<()> {
    mem::write(q, off, v).then_some(())
}

fn put3(q: u64, off: u64, v: [f32; 3]) -> Option<()> {
    for (i, x) in v.iter().enumerate() {
        put(q, off + 4 * i as u64, *x)?;
    }
    Some(())
}

fn get3(q: u64, off: u64) -> Option<[f32; 3]> {
    Some([mem::read(q, off)?, mem::read(q, off + 4)?, mem::read(q, off + 8)?])
}

/// One ray cast through the game's query, on the stepping thread (`g` its registers): `None` when the build's query
/// refused it (no filter's vtable, no stack to build it on, a call refused).
fn cast(g: &mut GuestCtx<'_>, ask: &Ask) -> Option<Answer> {
    let filter_vtable = mem::read_ptr(Location::rays_filterVtableSlot.addr(), 0)?;
    // (below the thread's own stack, as an event's parameters are put: the calls run under it)
    let q = g.sp().checked_sub(layout::QUERY_SIZE + layout::STACK_GAP)? & !0xf;
    mem::at(q, 0, layout::QUERY_SIZE)?;
    mem::write_bytes(q, 0, &[0u8; layout::QUERY_SIZE as usize]).then_some(())?;
    put(q, layout::Q_VTABLE, Location::rays_queryVtable.addr() + layout::VTABLE_PLUS)?;
    put3(q, layout::Q_FROM, ask.from)?;
    put3(q, layout::Q_TO, ask.to)?;
    put(q, layout::Q_FRACTION, -1.0f32)?;
    put(q, layout::Q_FILTER_PTR, q + layout::Q_FILTER)?;
    put(q, layout::Q_ONE_90, 1u32)?;
    put(q, layout::Q_ONE_114, 1u32)?;
    put(q, layout::Q_ONE_158, 1u64)?;
    put(q, layout::Q_FILTER, filter_vtable + layout::VTABLE_PLUS)?;
    for at in [layout::Q_FILTER_MASK, layout::Q_FILTER_MASK2] {
        put(q, at, layout::MASK_INIT[0])?;
        put(q, at + 8, layout::MASK_INIT[1])?;
    }
    call::rays::filter_init(g, q, q + layout::Q_FILTER, layout::PRESET_SCENERY).ok()?;
    let mask = mem::read::<u64>(q, layout::Q_FILTER_MASK)?;
    put(q, layout::Q_FILTER_MASK, mask & !layout::MASK_CLEARED)?;
    let layer = mem::read::<u32>(q, layout::Q_FILTER_LAYER)?;
    put(q, layout::Q_FILTER_LAYER, (layer & !layout::LAYER_BITS) | layout::RAY_LAYER)?;
    let flags = mem::read::<u8>(q, layout::Q_FLAGS)?;
    put(q, layout::Q_FLAGS, flags | layout::Q_FLAGS_CAST)?;
    let hit = call::rays::execute(g, q, q).ok()?;
    Some(Answer {
        hit: Some(hit & 1 != 0),
        position: get3(q, layout::Q_POSITION)?,
        normal: get3(q, layout::Q_NORMAL)?,
        distance: mem::read(q, layout::Q_DISTANCE)?,
    })
}

// ---- the slots ----

/// A slot's state.
const FREE: u32 = 0;
const ASKED: u32 = 1;
const CASTING: u32 = 2;
const DONE: u32 = 3;
const DROPPED: u32 = 4;

/// One slot: its state, the ask (the main thread's, before it is asked) and the answer (the step's, before it is
/// done), as atomic floats' bits ordered by the state.
struct Slot {
    state: AtomicU32,
    ask: [AtomicU32; 6],
    /// 1 hit, 0 a miss, -1 not cast.
    hit: AtomicI32,
    /// The position, the normal, the distance.
    answer: [AtomicU32; 7],
}

impl Slot {
    const fn new() -> Self {
        Self {
            state: AtomicU32::new(FREE),
            ask: [const { AtomicU32::new(0) }; 6],
            hit: AtomicI32::new(0),
            answer: [const { AtomicU32::new(0) }; 7],
        }
    }

    fn put_ask(&self, a: &Ask) {
        for (cell, v) in self.ask.iter().zip(a.from.iter().chain(&a.to)) {
            cell.store(v.to_bits(), Ordering::Relaxed);
        }
    }

    fn get_ask(&self) -> Ask {
        let f = |i: usize| f32::from_bits(self.ask[i].load(Ordering::Relaxed));
        Ask { from: [f(0), f(1), f(2)], to: [f(3), f(4), f(5)] }
    }

    fn put_answer(&self, a: &Answer) {
        self.hit.store(a.hit.map_or(-1, i32::from), Ordering::Relaxed);
        let values = a.position.iter().chain(&a.normal).chain([&a.distance]);
        for (cell, v) in self.answer.iter().zip(values) {
            cell.store(v.to_bits(), Ordering::Relaxed);
        }
    }

    fn get_answer(&self) -> Answer {
        let f = |i: usize| f32::from_bits(self.answer[i].load(Ordering::Relaxed));
        let hit = match self.hit.load(Ordering::Relaxed) {
            1 => Some(true),
            0 => Some(false),
            _ => None,
        };
        Answer { hit, position: [f(0), f(1), f(2)], normal: [f(3), f(4), f(5)], distance: f(6) }
    }
}

/// Every slot, and how many are asked and not yet taken by a step.
struct Rays {
    slots: [Slot; RAYS],
    waiting: AtomicU32,
    /// (the main thread's: whether the step sites are on)
    sites_on: AtomicBool,
}

static RAYS_NOW: Rays = Rays::new();

impl Rays {
    const fn new() -> Self {
        Self { slots: [const { Slot::new() }; RAYS], waiting: AtomicU32::new(0), sites_on: AtomicBool::new(false) }
    }

    /// The main thread: a free slot asked, its number; `None` when every slot is taken.
    fn ask(&self, a: &Ask) -> Option<usize> {
        let (i, slot) = self.slots.iter().enumerate().find(|(_, s)| s.state.load(Ordering::Acquire) == FREE)?;
        slot.put_ask(a);
        self.waiting.fetch_add(1, Ordering::AcqRel);
        slot.state.store(ASKED, Ordering::Release);
        Some(i)
    }

    /// The stepping thread: every asked slot taken, cast and made done (or freed, when its asker gave it up).
    fn step(&self, g: &mut GuestCtx<'_>, mut cast: impl FnMut(&mut GuestCtx<'_>, &Ask) -> Option<Answer>) {
        if self.waiting.load(Ordering::Acquire) == 0 {
            return;
        }
        for slot in &self.slots {
            if slot.state.compare_exchange(ASKED, CASTING, Ordering::AcqRel, Ordering::Acquire).is_err() {
                continue;
            }
            self.waiting.fetch_sub(1, Ordering::AcqRel);
            let answer = cast(g, &slot.get_ask()).unwrap_or_default();
            slot.put_answer(&answer);
            if slot.state.compare_exchange(CASTING, DONE, Ordering::Release, Ordering::Acquire).is_err() {
                // (dropped: its asker gave up)
                slot.state.store(FREE, Ordering::Release);
            }
        }
    }

    /// The main thread: a done slot's answer, and the slot freed; `None` while it waits or is being cast.
    fn take(&self, i: usize) -> Option<Answer> {
        let slot = self.slots.get(i)?;
        if slot.state.load(Ordering::Acquire) != DONE {
            return None;
        }
        let mut out = slot.get_answer();
        if out.hit == Some(false) {
            // (a miss: the ray's end, the whole length)
            let a = slot.get_ask();
            let d: [f32; 3] = core::array::from_fn(|k| a.to[k] - a.from[k]);
            out.position = a.to;
            out.normal = [0.0; 3];
            out.distance = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
        }
        slot.state.store(FREE, Ordering::Release);
        Some(out)
    }

    /// The main thread: the slot given up, freed now or by the step that casts it.
    fn cancel(&self, i: usize) {
        let Some(slot) = self.slots.get(i) else { return };
        match slot.state.compare_exchange(ASKED, FREE, Ordering::AcqRel, Ordering::Acquire) {
            Ok(_) => {
                self.waiting.fetch_sub(1, Ordering::AcqRel);
            }
            Err(CASTING) => {
                if let Err(DONE) = slot.state.compare_exchange(CASTING, DROPPED, Ordering::AcqRel, Ordering::Acquire) {
                    slot.state.store(FREE, Ordering::Release);
                }
            }
            Err(DONE) => slot.state.store(FREE, Ordering::Release),
            Err(_) => {}
        }
    }

    fn waiting(&self) -> u32 {
        self.waiting.load(Ordering::Acquire)
    }
}

/// Turns the step sites on or off.
fn sites(on: bool) {
    for name in SITES {
        let Some(site) = SiteId::by_name(name) else { continue };
        let handler = on.then_some(Handler::Fn(on_physics_stepped));
        if let Err(e) = chain::set_owner(site, handler) {
            host_sys::log::warn(&format!("mods: rays: {e}"));
        }
    }
}

/// A ray asked, on the main thread (`game_rays_ask`): its slot, or `None` when every slot is taken or the build has
/// no rays. The first ask turns the step sites on.
pub fn ask(_main: &MainThread, ask: &Ask) -> Option<usize> {
    if features() & ON == 0 {
        return None;
    }
    let slot = RAYS_NOW.ask(ask)?;
    if !RAYS_NOW.sites_on.swap(true, Ordering::Relaxed) {
        sites(true);
    }
    Some(slot)
}

/// The slot's answer, on the main thread (`game_rays_take`): when it was cast, the answer (the slot freed); `None`
/// while it waits or is being cast.
#[must_use]
pub fn take(_main: &MainThread, slot: usize) -> Option<Answer> {
    RAYS_NOW.take(slot)
}

/// The asker gives the slot up, on the main thread (`game_rays_cancel`): freed now, or by the step that casts it.
pub fn cancel(_main: &MainThread, slot: usize) {
    RAYS_NOW.cancel(slot);
}

/// Rays asked and not yet taken by a step (`game_rays_waiting`): any thread, one load.
#[must_use]
pub fn waiting() -> u32 {
    RAYS_NOW.waiting()
}

/// The step sites off, on the main thread, once nothing waits (`game_rays_idle`): the asker calls it when it has no
/// ray left.
pub fn idle(_main: &MainThread) {
    if !RAYS_NOW.sites_on.load(Ordering::Relaxed) || RAYS_NOW.waiting() != 0 {
        return;
    }
    RAYS_NOW.sites_on.store(false, Ordering::Relaxed);
    sites(false);
}

/// `physics.stepped` and `physics.steppedOther`, while rays are asked: every ray asked, cast on the stepping thread
/// (every register kept).
pub(crate) fn on_physics_stepped(cx: &mut SiteCx<'_, '_>) -> i32 {
    RAYS_NOW.step(cx.guest(), cast);
    0
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::locations::fake as locations;
    use host_sys::call::CallResult;
    use host_sys::fake;

    const ASK: Ask = Ask { from: [0.0, 10.0, 0.0], to: [0.0, 6.0, 3.0] };

    fn ctx() -> guest::Ctx {
        guest::Ctx::zeroed()
    }

    #[test]
    fn a_ray_is_asked_cast_and_taken() {
        let r = Rays::new();
        let i = r.ask(&ASK).unwrap();
        assert_eq!(r.waiting(), 1);
        assert_eq!(r.take(i), None, "waits");
        let mut raw = ctx();
        let mut g = GuestCtx::new(&mut raw);
        r.step(&mut g, |_, a| {
            assert_eq!(*a, ASK);
            Some(Answer { hit: Some(true), position: [0.0, 8.0, 1.5], normal: [0.0, 1.0, 0.0], distance: 2.5 })
        });
        assert_eq!(r.waiting(), 0);
        let a = r.take(i).unwrap();
        assert_eq!((a.hit, a.position, a.distance), (Some(true), [0.0, 8.0, 1.5], 2.5));
        assert_eq!(r.take(i), None, "taken once");
        assert_eq!(r.ask(&ASK), Some(i), "the slot is free again");
    }

    #[test]
    fn a_miss_reads_as_the_whole_ray_and_a_refused_cast_as_no_world() {
        let r = Rays::new();
        let miss = r.ask(&ASK).unwrap();
        let refused = r.ask(&ASK).unwrap();
        let mut raw = ctx();
        let mut g = GuestCtx::new(&mut raw);
        let mut n = 0;
        r.step(&mut g, |_, _| {
            n += 1;
            (n == 1).then_some(Answer { hit: Some(false), normal: [9.0; 3], ..Answer::default() })
        });
        let a = r.take(miss).unwrap();
        assert_eq!((a.hit, a.position, a.normal, a.distance), (Some(false), ASK.to, [0.0; 3], 5.0));
        assert_eq!(r.take(refused).unwrap().hit, None);
    }

    #[test]
    fn a_cancelled_ray_is_freed_or_dropped_for_the_step() {
        let r = Rays::new();
        let i = r.ask(&ASK).unwrap();
        r.cancel(i);
        assert_eq!(r.waiting(), 0);
        assert_eq!(r.slots[i].state.load(Ordering::Relaxed), FREE);
        // (given up while the step casts it: the step frees it)
        let i = r.ask(&ASK).unwrap();
        let mut raw = ctx();
        let mut g = GuestCtx::new(&mut raw);
        r.step(&mut g, |_, _| {
            r.cancel(i);
            assert_eq!(r.slots[i].state.load(Ordering::Relaxed), DROPPED);
            Some(Answer::default())
        });
        assert_eq!(r.slots[i].state.load(Ordering::Relaxed), FREE);
        assert_eq!(r.take(i), None);
    }

    #[test]
    fn every_slot_taken_refuses_an_ask() {
        let r = Rays::new();
        for _ in 0..RAYS {
            assert!(r.ask(&ASK).is_some());
        }
        assert_eq!(r.ask(&ASK), None);
    }

    #[test]
    fn the_query_is_built_as_the_ground_check_builds_it() {
        const STACK: u64 = 0x8000_0000;
        const SLOT: u64 = 0x8100_0000;
        const QUERY_VTABLE: u64 = 0x8200_0000;
        fake::reset();
        locations::reset();
        fake::map(STACK, 0x2000);
        fake::map(SLOT, 0x100);
        fake::write_u64(SLOT, 0x8300_0000);
        locations::set(Location::rays_filterVtableSlot, SLOT);
        locations::set(Location::rays_queryVtable, QUERY_VTABLE);
        locations::set(Location::rays_filterInit, 0x8400_0000);
        locations::set(Location::rays_execute, 0x8400_0100);
        let sp = STACK + 0x1000;
        let q = (sp - 0x180 - 0x40) & !0xf;
        fake::add_function(0x8400_0000, move |a| {
            assert_eq!(a, [q + 0x128, 48]);
            // (the preset fills the masks and the layer)
            fake::write_u64(q + 0x138, u64::MAX);
            fake::write_u32(q + 0x130, 0xffff_ffff);
            CallResult::default()
        });
        fake::add_function(0x8400_0100, move |a| {
            assert_eq!(a, [q]);
            let u64_at = |o: u64| u64::from_le_bytes(fake::read(q + o, 8).try_into().unwrap());
            assert_eq!(u64_at(0), QUERY_VTABLE + 0x10);
            assert_eq!(u64_at(0x60), q + 0x128);
            assert_eq!(u64_at(0x128), 0x8300_0010);
            assert_eq!(u64_at(0x138), !0xc000, "bits 14 and 15 cleared after the preset");
            assert_eq!(u64_at(0x148), 0x3f_ffff);
            assert_eq!(fake::read(q + 0x130, 4), 0xffff_ffc3u32.to_le_bytes(), "the ray's layer, 3");
            assert_eq!(fake::read(q + 0x118, 1), [4]);
            assert_eq!(fake::read(q + 0x3c, 4), (-1.0f32).to_le_bytes());
            assert_eq!(fake::read(q + 0x18, 4), 6.0f32.to_le_bytes(), "the end's y");
            fake::write_u32(q + 0x28, 7.5f32.to_bits());
            fake::write_u32(q + 0x34, 1.0f32.to_bits());
            fake::write_u32(q + 0x40, 2.5f32.to_bits());
            CallResult { x0: 1, ..CallResult::default() }
        });
        let mut raw = ctx();
        raw.x[31] = sp;
        let mut g = GuestCtx::new(&mut raw);
        let a = cast(&mut g, &ASK).unwrap();
        assert_eq!(a.hit, Some(true));
        assert_eq!(a.position, [0.0, 7.5, 0.0]);
        assert_eq!(a.normal, [0.0, 1.0, 0.0]);
        assert_eq!(a.distance, 2.5);
        raw.x[31] = 0x100;
        let mut g = GuestCtx::new(&mut raw);
        assert_eq!(cast(&mut g, &ASK), None, "no stack to build it on");
    }
}
