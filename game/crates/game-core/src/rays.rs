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
//! The query is built as the game's own ground check (f_80e865e0) builds it on its stack ([`crate::layout::rays`]),
//! its filter set from the game's preset of every layer and then given the entity layers of the kinds asked ([`Kind`]:
//! the ground, objects, characters, Link, water, each layer checked in a run), and an actor's collision group to pass
//! through. A hit's kind is found by casting again with one kind's layers at a time until the same body is hit; every
//! hit along a ray is the ray cast on from just past each hit. docs/dev/reference/world.md has what was read and run.

use core::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Mutex, PoisonError};

use game_sites::chain::{self, Handler};
use game_sites::{MainThread, SiteCx, SiteId};
use guest::GuestCtx;

use crate::call;
use crate::layout::rays as layout;
use crate::locations::Location;
use crate::mem;

/// Rays waiting or being cast at once, every asker's together.
pub const RAYS: usize = 256;

/// The hits of one ray that asks for every hit along it, at most.
pub const ALL_MAX: usize = 16;

/// The two step sites the rays are cast at.
const SITES: [&str; 2] = ["physics.stepped", "physics.steppedOther"];

/// What a ray hits, by kind (the API's `RayKind`, in its order): each a set of the filter's entity layers.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Kind {
    /// The ground, floors, walls, buildings, trees, fixed furniture.
    #[default]
    Ground = 0,
    /// Doors, chests, pots, rocks.
    Object = 1,
    /// Enemies and people.
    Character = 2,
    /// Link.
    Player = 3,
    /// Water's surface.
    Water = 4,
}

impl Kind {
    /// Every kind, in the API's order.
    pub const ALL: [Kind; 5] = [Kind::Ground, Kind::Object, Kind::Character, Kind::Player, Kind::Water];

    /// Its bit in a set of kinds.
    #[must_use]
    pub const fn bit(self) -> u8 {
        1 << self as u8
    }

    /// Its entity layers.
    #[must_use]
    pub const fn layers(self) -> u64 {
        match self {
            Kind::Ground => layout::LAYERS_GROUND,
            Kind::Object => layout::LAYERS_OBJECT,
            Kind::Character => layout::LAYERS_CHARACTER,
            Kind::Player => layout::LAYERS_PLAYER,
            Kind::Water => layout::LAYERS_WATER,
        }
    }
}

/// The scenery (the ground's kind alone): what a camera's ray stops at.
pub const KINDS_SCENERY: u8 = Kind::Ground.bit();
/// What a mod's ray hits unless it says otherwise: all but Link (a ray from Link stops not on him at 0).
pub const KINDS_DEFAULT: u8 = Kind::Ground.bit() | Kind::Object.bit() | Kind::Character.bit() | Kind::Water.bit();

/// The entity layers of a set of kinds.
#[must_use]
pub fn layers_of(kinds: u8) -> u64 {
    Kind::ALL.iter().filter(|k| kinds & k.bit() != 0).fold(0, |m, k| m | k.layers())
}

/// A collision group a ray passes through (an actor's bodies share one: `ignore`), as the game's helper reads it.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Group {
    /// The group.
    pub group: u32,
    /// Its flag (the info's `+9 & 0xf0` set).
    pub flag: bool,
}

/// A ray asked: metres, the game's own axes.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Ask {
    /// Its start.
    pub from: [f32; 3],
    /// Its end.
    pub to: [f32; 3],
    /// What it hits: [`Kind`] bits.
    pub kinds: u8,
    /// A group it passes through.
    pub group: Option<Group>,
    /// Every hit along it (at most [`ALL_MAX`], nearest first, each body once), not the nearest alone.
    pub all: bool,
}

impl Ask {
    /// A ray against the scenery alone, its nearest hit (a camera's).
    #[must_use]
    pub const fn scenery(from: [f32; 3], to: [f32; 3]) -> Self {
        Self { from, to, kinds: KINDS_SCENERY, group: None, all: false }
    }
}

/// One hit of a ray.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Hit {
    /// Where.
    pub position: [f32; 3],
    /// The surface's direction there.
    pub normal: [f32; 3],
    /// Metres from the ray's start.
    pub distance: f32,
    /// What it hit.
    pub kind: Kind,
    /// The hit body's handle (0: none read), for the actor it belongs to ([`actor_handles`]).
    pub body: u64,
    /// The ray started inside it.
    pub inside: bool,
}

/// A ray's answer: its nearest hit's fields, and an `all` ray's further hits.
#[derive(Debug, Clone, PartialEq, Default)]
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
    /// What it hit (a hit only).
    pub kind: Kind,
    /// The hit body's handle (a hit only; 0 none read).
    pub body: u64,
    /// The ray started inside what it hit.
    pub inside: bool,
    /// An `all` ray's hits after the nearest, nearest first.
    pub more: Vec<Hit>,
}

impl Answer {
    /// The answer of a cast's hits, nearest first: none, a miss.
    fn of(hits: Vec<Hit>) -> Self {
        let mut hits = hits.into_iter();
        let Some(h) = hits.next() else { return Self { hit: Some(false), ..Self::default() } };
        Self {
            hit: Some(true),
            position: h.position,
            normal: h.normal,
            distance: h.distance,
            kind: h.kind,
            body: h.body,
            inside: h.inside,
            more: hits.collect(),
        }
    }

    /// Every hit, nearest first (a miss or no cast: none).
    #[must_use]
    pub fn hits(&self) -> Vec<Hit> {
        if self.hit != Some(true) {
            return Vec::new();
        }
        let first = Hit {
            position: self.position,
            normal: self.normal,
            distance: self.distance,
            kind: self.kind,
            body: self.body,
            inside: self.inside,
        };
        core::iter::once(first).chain(self.more.iter().copied()).collect()
    }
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

// ---- the actors' bodies (the main thread's, for an ask's group and a hit's actor) ----

/// A rigid body's handle, as a hit reports a body (f_8121dd00's): 0 when none.
#[must_use]
pub fn body_handle(body: u64) -> u64 {
    let Some(h) = mem::read_ptr(body, layout::BODY_HANDLE) else { return 0 };
    mem::read::<u64>(h, 8).unwrap_or(0)
}

/// An actor's bodies: its main rigid body, its character controller's own, and the body the controller drives (Link's,
/// found in a run by its handle).
fn actor_bodies(actor: u64) -> Vec<u64> {
    let mut out: Vec<u64> = crate::actors::body(actor).into_iter().collect();
    if let Some(c) = crate::actors::controller(actor) {
        out.extend(mem::read_ptr(c, layout::CONTROLLER_BODY));
        if let Some(driver) = mem::read_ptr(c, layout::CONTROLLER_DRIVER) {
            out.extend(mem::read_ptr(driver, layout::DRIVER_BODY));
        }
    }
    out
}

/// The handles of an actor's bodies (at its address), for the actor a hit belongs to: none read, none.
#[must_use]
pub fn actor_handles(actor: u64) -> Vec<u64> {
    actor_bodies(actor).into_iter().map(body_handle).filter(|h| *h != 0).collect()
}

/// The collision group an actor's bodies share, as the game's own helper reads it from a body (f_803f2dd0): a ray
/// asked with it passes through them (`ignore`). `None` when none could be read.
#[must_use]
pub fn actor_group(actor: u64) -> Option<Group> {
    actor_bodies(actor).into_iter().find_map(|b| {
        let info = mem::read_ptr(b, layout::BODY_GROUP_INFO)?;
        let group = mem::read::<u32>(info, layout::INFO_GROUP)?;
        let flag = mem::read::<u8>(info, layout::INFO_FLAG)?;
        Some(Group { group, flag: flag & 0xf0 != 0 })
    })
}

// ---- the cast (the stepping thread's) ----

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

fn dist(a: [f32; 3], b: [f32; 3]) -> f32 {
    ((b[0] - a[0]).powi(2) + (b[1] - a[1]).powi(2) + (b[2] - a[2]).powi(2)).sqrt()
}

/// A hit as the query gives it.
struct Raw {
    pos: [f32; 3],
    normal: [f32; 3],
    body: u64,
}

/// The game's nearest hit from `a` to `b`, on these layers: `Some(None)` when it hit nothing, `None` when the build's
/// query refused it (no filter's vtable, no stack to build it on, a call refused).
fn raw(g: &mut GuestCtx<'_>, a: [f32; 3], b: [f32; 3], layers: u64, group: Option<Group>) -> Option<Option<Raw>> {
    if layers == 0 {
        return Some(None);
    }
    let filter_vtable = mem::read_ptr(Location::rays_filterVtableSlot.addr(), 0)?;
    // (below the thread's own stack, as an event's parameters are put: the calls run under it)
    let q = g.sp().checked_sub(layout::QUERY_SIZE + layout::STACK_GAP)? & !0xf;
    mem::at(q, 0, layout::QUERY_SIZE)?;
    mem::write_bytes(q, 0, &[0u8; layout::QUERY_SIZE as usize]).then_some(())?;
    put(q, layout::Q_VTABLE, Location::rays_queryVtable.addr() + layout::VTABLE_PLUS)?;
    put3(q, layout::Q_FROM, a)?;
    put3(q, layout::Q_TO, b)?;
    put(q, layout::Q_FRACTION, -1.0f32)?;
    put(q, layout::Q_FILTER_PTR, q + layout::Q_FILTER)?;
    put(q, layout::Q_ONE_90, 1u32)?;
    put(q, layout::Q_ONE_114, 1u32)?;
    put(q, layout::Q_ONE_158, 1u64)?;
    put(q, layout::Q_BODY, u64::MAX)?;
    put(q, layout::Q_FILTER, filter_vtable + layout::VTABLE_PLUS)?;
    for at in [layout::Q_FILTER_MASK, layout::Q_FILTER_MASK2] {
        put(q, at, layout::MASK_INIT[0])?;
        put(q, at + 8, layout::MASK_INIT[1])?;
    }
    call::rays::filter_init(g, q, q + layout::Q_FILTER, layout::PRESET_ALL).ok()?;
    // (the entity layers by kind, bits 14 and 15 cleared as the game's own rays; the game's sub-layers)
    put(q, layout::Q_FILTER_MASK, layers & !layout::MASK_CLEARED)?;
    put(q, layout::Q_FILTER_MASK + 8, layout::SUBLAYERS)?;
    let mut layer = (mem::read::<u32>(q, layout::Q_FILTER_LAYER)? & !layout::LAYER_BITS) | layout::RAY_LAYER;
    if let Some(gr) = group {
        // (the group it passes through, as f_80e86ac0 puts it in a ray's filter)
        if gr.flag {
            layer |= layout::LAYER_GROUP_FLAG;
        }
        put(q, layout::Q_FILTER_GROUP, gr.group)?;
        put(q, layout::Q_GROUP, gr.group)?;
        put(q, layout::Q_GROUP_FLAG, u8::from(gr.flag))?;
    }
    put(q, layout::Q_FILTER_LAYER, layer)?;
    let flags = mem::read::<u8>(q, layout::Q_FLAGS)?;
    put(q, layout::Q_FLAGS, flags | layout::Q_FLAGS_CAST)?;
    let hit = call::rays::execute(g, q, q).ok()?;
    if hit & 1 == 0 || mem::read::<u8>(q, layout::Q_HIT)? & 1 == 0 {
        return Some(None);
    }
    let (pos, normal) = (get3(q, layout::Q_POSITION)?, get3(q, layout::Q_NORMAL)?);
    if !pos.iter().chain(&normal).all(|v| v.is_finite()) {
        return Some(None);
    }
    let body = mem::read::<u64>(q, layout::Q_BODY)?;
    Some(Some(Raw { pos, normal, body: if body == u64::MAX { 0 } else { body } }))
}

/// The same body hit again: by its handle, or without one at the same place.
fn same(h: &Raw, g: &Raw) -> bool {
    if h.body != 0 && g.body != 0 { h.body == g.body } else { dist(h.pos, g.pos) < 0.01 }
}

/// Which of the asked kinds a hit is: the ray again with one kind's layers at a time, the commonest first, until the
/// same body is hit (the last kind left needs no cast). `None`: a cast refused.
fn classify(g: &mut GuestCtx<'_>, a: [f32; 3], b: [f32; 3], kinds: u8, group: Option<Group>, h: &Raw) -> Option<Kind> {
    const ORDER: [Kind; 5] = [Kind::Ground, Kind::Character, Kind::Object, Kind::Water, Kind::Player];
    let mut left = kinds;
    for k in ORDER {
        if left & k.bit() == 0 {
            continue;
        }
        if left & !k.bit() == 0 {
            return Some(k);
        }
        if raw(g, a, b, k.layers(), group)?.is_some_and(|x| same(h, &x)) {
            return Some(k);
        }
        left &= !k.bit();
    }
    Some(Kind::Ground)
}

/// Steps a ray takes through a body to find where it leaves it, at most (5 m).
const THROUGH_STEPS: usize = 50;

/// A hit to tell, the place its cast started (for `inside`), and its kind when known (else the kinds to tell it among).
struct Next {
    raw: Raw,
    start: [f32; 3],
    kind: Result<Kind, u8>,
}

/// The ray's line: its start, its direction, its length, a point `d` metres along it.
struct Line {
    from: [f32; 3],
    dir: [f32; 3],
    len: f32,
}

impl Line {
    fn of(ask: &Ask) -> Self {
        let len = dist(ask.from, ask.to);
        let dir = core::array::from_fn(|i| if len > 0.0 { (ask.to[i] - ask.from[i]) / len } else { 0.0 });
        Self { from: ask.from, dir, len }
    }

    fn at(&self, d: f32) -> [f32; 3] {
        core::array::from_fn(|i| self.from[i] + self.dir[i] * d)
    }
}

/// What the ray meets past the body `h` (of `kind`, `d` metres along it): the other kinds' nearest, cast from just past
/// it (a cast that starts inside a body meets it at once, so the same kind is not asked there), and the same kind's
/// next, cast from where the ray has left the body (stepped through 10 cm at a time; a body of that kind met at once
/// there, overlapping it, is the same thing: Link's two bodies are one hit). The nearer of the two. `None`: a cast
/// refused.
fn after(g: &mut GuestCtx<'_>, ask: &Ask, line: &Line, h: &Raw, kind: Kind, d: f32) -> Option<Option<Next>> {
    let first = d + 0.01;
    if first >= line.len {
        return Some(None);
    }
    let others = ask.kinds & !kind.bit();
    let start = line.at(first);
    let other = raw(g, start, ask.to, layers_of(others), ask.group)?.map(|raw| Next { raw, start, kind: Err(others) });
    let mut same_kind = None;
    let mut s = first;
    for _ in 0..THROUGH_STEPS {
        let at = line.at(s);
        match raw(g, at, ask.to, kind.layers(), ask.group)? {
            None => break,
            Some(x) if same(&x, h) || dist(at, x.pos) < 1e-3 => {
                s += 0.1;
                if s >= line.len {
                    break;
                }
            }
            Some(x) => {
                same_kind = Some(Next { raw: x, start: at, kind: Ok(kind) });
                break;
            }
        }
    }
    let far = |n: &Next| dist(line.from, n.raw.pos);
    Some(match (other, same_kind) {
        (Some(a), Some(b)) => Some(if far(&b) < far(&a) { b } else { a }),
        (a, b) => a.or(b),
    })
}

/// One ray cast through the game's query, on the stepping thread (`g` its registers): its nearest hit, or every hit
/// along it ([`after`] each). `None` when the build's query refused it.
fn cast(g: &mut GuestCtx<'_>, ask: &Ask) -> Option<Answer> {
    let line = Line::of(ask);
    let max = if ask.all { ALL_MAX } else { 1 };
    let mut next = raw(g, ask.from, ask.to, layers_of(ask.kinds), ask.group)?.map(|raw| Next {
        raw,
        start: ask.from,
        kind: Err(ask.kinds),
    });
    let mut hits = Vec::new();
    while let Some(n) = next.take() {
        let d = dist(ask.from, n.raw.pos);
        if d >= line.len {
            break;
        }
        let kind = match n.kind {
            Ok(k) => k,
            Err(among) => classify(g, n.start, ask.to, among, ask.group, &n.raw)?,
        };
        hits.push(Hit {
            position: n.raw.pos,
            normal: n.raw.normal,
            distance: d,
            kind,
            body: n.raw.body,
            inside: dist(n.start, n.raw.pos) < 1e-3,
        });
        if hits.len() >= max {
            break;
        }
        next = after(g, ask, &line, &n.raw, kind, d)?;
    }
    Some(Answer::of(hits))
}

// ---- the slots ----

/// A slot's state.
const FREE: u32 = 0;
const ASKED: u32 = 1;
const CASTING: u32 = 2;
const DONE: u32 = 3;
const DROPPED: u32 = 4;

/// One slot: its state, the ask (the main thread's, before it is asked) and the answer (the step's, before it is
/// done). Which side may touch the ask and the answer is the state's: their locks are never contended.
struct Slot {
    state: AtomicU32,
    ask: Mutex<Ask>,
    /// The answer, `None` while not cast.
    answer: Mutex<Option<Answer>>,
}

impl Slot {
    const fn new() -> Self {
        Self {
            state: AtomicU32::new(FREE),
            ask: Mutex::new(Ask { from: [0.0; 3], to: [0.0; 3], kinds: 0, group: None, all: false }),
            answer: Mutex::new(None),
        }
    }

    fn put_ask(&self, a: &Ask) {
        *self.ask.lock().unwrap_or_else(PoisonError::into_inner) = *a;
    }

    fn get_ask(&self) -> Ask {
        *self.ask.lock().unwrap_or_else(PoisonError::into_inner)
    }

    fn put_answer(&self, a: Answer) {
        *self.answer.lock().unwrap_or_else(PoisonError::into_inner) = Some(a);
    }

    fn get_answer(&self) -> Answer {
        self.answer.lock().unwrap_or_else(PoisonError::into_inner).take().unwrap_or_default()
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
            slot.put_answer(answer);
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

    const ASK: Ask = Ask::scenery([0.0, 10.0, 0.0], [0.0, 6.0, 3.0]);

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
            Some(Answer {
                hit: Some(true),
                position: [0.0, 8.0, 1.5],
                normal: [0.0, 1.0, 0.0],
                distance: 2.5,
                ..Answer::default()
            })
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

    /// A made-up world straight down x 0, z 0: a Keese (a character) from y 8 down to 7.9, Link from 7.5 down to the
    /// floor at 6 as two overlapping bodies (as the game's Link is), the floor a one-sided surface at 6. The executor
    /// answers as the game's: a cast that starts inside a body meets it at once, else the nearest top below the start,
    /// on the entity layers it asks for, past a group it passes through.
    fn world_below(stack: u64) -> std::rc::Rc<std::cell::RefCell<Vec<u32>>> {
        const SLOT: u64 = 0x8100_0000;
        fake::reset();
        locations::reset();
        fake::map(stack, 0x2000);
        fake::map(SLOT, 0x100);
        fake::write_u64(SLOT, 0x8300_0000);
        locations::set(Location::rays_filterVtableSlot, SLOT);
        locations::set(Location::rays_queryVtable, 0x8200_0000);
        locations::set(Location::rays_filterInit, 0x8400_0000);
        locations::set(Location::rays_execute, 0x8400_0100);
        fake::add_function(0x8400_0000, |_| CallResult::default());
        let groups = std::rc::Rc::new(std::cell::RefCell::new(Vec::new()));
        let seen = std::rc::Rc::clone(&groups);
        fake::add_function(0x8400_0100, move |a| {
            let q = a[0];
            let f32_at = |o: u64| f32::from_le_bytes(fake::read(q + o, 4).try_into().unwrap());
            let u64_at = |o: u64| u64::from_le_bytes(fake::read(q + o, 8).try_into().unwrap());
            let u32_at = |o: u64| u32::from_le_bytes(fake::read(q + o, 4).try_into().unwrap());
            seen.borrow_mut().push(u32_at(0x134));
            let (y0, mask, group) = (f32_at(0x0c), u64_at(0x138), u32_at(0x134));
            // (each: its top, its bottom, its layer, its handle, its group; the floor has no inside)
            let bodies = [
                (8.0f32, 7.9f32, layout::LAYERS_CHARACTER, 5u64, 0u32),
                (7.5, 6.0, layout::LAYERS_PLAYER, 6, 7),
                (7.49, 6.0, layout::LAYERS_PLAYER, 16, 7),
                (6.0, 6.0, 1 << 6, 9, 0),
            ];
            let met = bodies
                .iter()
                .filter(|(_, _, l, _, g)| mask & l != 0 && (*g == 0 || group != *g))
                .filter_map(|(top, bottom, _, h, _)| match () {
                    () if y0 < *top && y0 > *bottom => Some((y0, *h)),
                    () if *top <= y0 => Some((*top, *h)),
                    () => None,
                })
                .max_by(|a, b| a.0.total_cmp(&b.0));
            let Some((y, h)) = met else { return CallResult::default() };
            fake::write(q + 0x20, &[1]);
            fake::write_u32(q + 0x28, y.to_bits());
            fake::write_u32(q + 0x34, 1.0f32.to_bits());
            fake::write_u64(q + 0x120, h);
            CallResult { x0: 1, ..CallResult::default() }
        });
        groups
    }

    #[test]
    fn a_hits_kind_every_hit_along_a_ray_and_an_actor_passed_through() {
        const STACK: u64 = 0x8000_0000;
        let groups = world_below(STACK);
        let mut raw = ctx();
        raw.x[31] = STACK + 0x1000;
        let mut g = GuestCtx::new(&mut raw);
        let down = |kinds, group, all| Ask { from: [0.0, 10.0, 0.0], to: [0.0, 0.0, 0.0], kinds, group, all };
        // (the default kinds: the Keese first, told a character by a cast with the characters' layers alone)
        let a = cast(&mut g, &down(KINDS_DEFAULT, None, false)).unwrap();
        assert_eq!((a.hit, a.kind, a.body, a.position[1]), (Some(true), Kind::Character, 5, 8.0));
        assert!((a.distance - 2.0).abs() < 1e-6 && a.more.is_empty());
        // (every hit: the Keese, then the ground; Link is not asked for)
        let all = cast(&mut g, &down(KINDS_DEFAULT, None, true)).unwrap();
        let kinds: Vec<(Kind, u64)> = all.hits().iter().map(|h| (h.kind, h.body)).collect();
        assert_eq!(kinds, [(Kind::Character, 5), (Kind::Ground, 9)]);
        // (Link asked for: between them; with his group passed through, not)
        // (Link once, though two bodies; the floor at his feet, not past it)
        let all = cast(&mut g, &down(KINDS_DEFAULT | Kind::Player.bit(), None, true)).unwrap();
        let kinds: Vec<(Kind, f32)> = all.hits().iter().map(|h| (h.kind, h.position[1])).collect();
        assert_eq!(kinds, [(Kind::Character, 8.0), (Kind::Player, 7.5), (Kind::Ground, 6.0)]);
        // (from inside Link: him at once, inside)
        let from_chest = Ask { from: [0.0, 7.0, 0.0], ..down(Kind::Player.bit(), None, false) };
        let a = cast(&mut g, &from_chest).unwrap();
        assert_eq!((a.kind, a.inside, a.distance), (Kind::Player, true, 0.0));
        let past = cast(&mut g, &down(Kind::Player.bit() | KINDS_SCENERY, Some(Group { group: 7, flag: true }), true));
        assert_eq!(past.unwrap().hits().iter().map(|h| h.kind).collect::<Vec<_>>(), [Kind::Ground]);
        assert!(groups.borrow().contains(&7), "the group is in the filter");
        // (nothing asked: a miss, with no cast)
        let n = groups.borrow().len();
        assert_eq!(cast(&mut g, &down(0, None, false)).unwrap().hit, Some(false));
        assert_eq!(groups.borrow().len(), n);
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
            assert_eq!(a, [q + 0x128, 48], "the preset of every layer");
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
            assert_eq!(u64_at(0x138), layout::LAYERS_GROUND, "the scenery's layers in place of the preset's");
            assert_eq!(u64_at(0x140), layout::SUBLAYERS);
            assert_eq!(u64_at(0x120), u64::MAX, "no body before a hit");
            assert_eq!(u64_at(0x148), 0x3f_ffff);
            assert_eq!(fake::read(q + 0x130, 4), 0xffff_ffc3u32.to_le_bytes(), "the ray's layer, 3");
            assert_eq!(fake::read(q + 0x118, 1), [4]);
            assert_eq!(fake::read(q + 0x3c, 4), (-1.0f32).to_le_bytes());
            assert_eq!(fake::read(q + 0x18, 4), 6.0f32.to_le_bytes(), "the end's y");
            fake::write_u32(q + 0x28, 7.5f32.to_bits());
            fake::write_u32(q + 0x34, 1.0f32.to_bits());
            fake::write_u32(q + 0x40, 2.5f32.to_bits());
            fake::write(q + 0x20, &[1]);
            fake::write_u64(q + 0x120, 0x77);
            CallResult { x0: 1, ..CallResult::default() }
        });
        let mut raw = ctx();
        raw.x[31] = sp;
        let mut g = GuestCtx::new(&mut raw);
        let a = cast(&mut g, &ASK).unwrap();
        assert_eq!(a.hit, Some(true));
        assert_eq!(a.position, [0.0, 7.5, 0.0]);
        assert_eq!(a.normal, [0.0, 1.0, 0.0]);
        assert!((a.distance - 2.5).abs() < 1e-6, "from the ray's start: {}", a.distance);
        assert_eq!((a.kind, a.body, a.inside), (Kind::Ground, 0x77, false), "one kind asked: no cast to tell it");
        raw.x[31] = 0x100;
        let mut g = GuestCtx::new(&mut raw);
        assert_eq!(cast(&mut g, &ASK), None, "no stack to build it on");
    }
}
