//! The gameplay camera, for mods: its view as the game last built it, and a view a mod sets in its place.
//!
//! The game's half runs where the free camera and the field-of-view setting already sit: the free camera's view site
//! (camera zero's view, after the game's own camera update) calls [`view_hook`] and, once the frame's view matrix is
//! written, [`matrix_hook`]; the lens site (the projection's vertical angle) calls [`fov_hook`] and, with the
//! projection, [`near_hook`] (a rig's near plane, [`crate::layout::camera`]). The mod API reads and
//! sets the camera at the acquire phase ([`watch`], [`last`], [`set`]). docs/dev/reference/camera.md has the whole.
//!
//! A mod's view is a rig ([`View`]): the view hook works it out each time the game builds its view, from Link's feet
//! and facing when it is attached to him (read there, bounded reads), its target point or its yaw and pitch, and its
//! blend in from the game's view, so it has no frame of delay.
//!
//! Those hooks may run on the game's job workers, so two records are shared, each under a sequence count: the view as
//! the hooks last saw it (the hooks write it, the main thread reads it) and the override (the main thread writes it,
//! the hooks read it). A writer takes its record's count from even to odd with a compare-and-swap, writes, and stores
//! it even again; a reader copies the record between two equal even counts and throws a torn copy away. The records
//! are 8-byte atomic words, loaded and stored relaxed, so a copy made while a writer writes is a torn copy, never a
//! data race. A hook skips a record another thread is writing (the next build records it again); the main thread's
//! writes wait for it, as they must land (the override, and a new watch's reset of the matrix). Watching carries a
//! generation, counted once more by each new watch inside the record's count: a hook writes only for the watch it
//! looked at, so one in flight across a new watch never writes over its reset.
//!
//! With nothing watched or overridden (no mod uses the camera), each hook costs two loads ([`active`]).

use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering, fence};

use crate::layout::camera as layout;

/// A view built within this long ago (in ns of the host's clock) is the camera now; none is (a title screen, a load)
/// when the last is older.
pub const LIVE_NS: i64 = 250_000_000;

/// The camera's view, as the game last built it.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Camera {
    /// The eye, in metres, the game's axes (y up).
    pub eye: [f64; 3],
    /// What it looks at, likewise.
    pub target: [f64; 3],
    /// The vertical angle the projection was built with, in radians; 0 when unknown.
    pub fov: f64,
    /// When the view was last built (the host's clock, ns).
    pub at_ns: i64,
    /// The view matrix the frame is drawn with (the view's +8 after the hooks: the game's, the free camera's or a
    /// mod's), as the game lays it out: world to view, row-major 3x4, rows right, up and back (the view looks along
    /// -back), column 3 `-dot(row, eye)`.
    pub matrix: [f32; 12],
    /// When the matrix was recorded; 0 while none was recorded since watching began.
    pub matrix_ns: i64,
}

impl Camera {
    /// The field of view in radians, `None` when it is not known.
    #[must_use]
    pub fn fov(&self) -> Option<f64> {
        (self.fov > 0.0).then_some(self.fov)
    }

    /// The view matrix, `None` while none was recorded since watching began.
    #[must_use]
    pub fn matrix(&self) -> Option<&[f32; 12]> {
        (self.matrix_ns != 0).then_some(&self.matrix)
    }
}

/// What [`last`] found.
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Last {
    /// The view the game built within [`LIVE_NS`].
    Live(Camera),
    /// No view is live (none built yet, or the last one is older than [`LIVE_NS`]).
    NotLive,
    /// Every copy was torn by the hooks' writes: the caller keeps what it had.
    Torn,
}

// ---- the records ----

const LAST_WORDS: usize = 15;
const SET_WORDS: usize = 18;

/// A record of `N` 8-byte words under a sequence count (odd while written).
struct Seq<const N: usize> {
    seq: AtomicU32,
    words: [AtomicU64; N],
}

impl<const N: usize> Seq<N> {
    const fn new() -> Self {
        Self { seq: AtomicU32::new(0), words: [const { AtomicU64::new(0) }; N] }
    }

    /// The count taken odd: the even count it had; `None` while another thread has it (with `wait`: spins until it
    /// gives it).
    fn take(&self, wait: bool) -> Option<u32> {
        loop {
            let v = self.seq.load(Ordering::Relaxed);
            if v & 1 == 0 && self.seq.compare_exchange(v, v + 1, Ordering::Acquire, Ordering::Relaxed).is_ok() {
                // (the odd count before any of the words written after it)
                fence(Ordering::Release);
                return Some(v);
            }
            if !wait {
                return None;
            }
            core::hint::spin_loop();
        }
    }

    fn give(&self, s: u32) {
        self.seq.store(s.wrapping_add(2), Ordering::Release);
    }

    fn words_out(&self) -> [u64; N] {
        core::array::from_fn(|i| self.words[i].load(Ordering::Relaxed))
    }

    fn words_in(&self, w: &[u64; N]) {
        for (a, v) in self.words.iter().zip(w) {
            a.store(*v, Ordering::Relaxed);
        }
    }

    /// A whole copy between two equal even counts, `None` when every try was torn.
    fn copy(&self) -> Option<[u64; N]> {
        for _ in 0..64 {
            let a = self.seq.load(Ordering::Acquire);
            if a & 1 != 0 {
                continue;
            }
            let w = self.words_out();
            fence(Ordering::Acquire);
            if self.seq.load(Ordering::Relaxed) == a {
                return Some(w);
            }
        }
        None
    }
}

// (a camera's words: the eye 0-2, the target 3-5, the fov 6, at_ns 7, the matrix two floats a word 8-13, matrix_ns 14)
fn camera_to_words(c: &Camera) -> [u64; LAST_WORDS] {
    let mut w = [0u64; LAST_WORDS];
    for (slot, v) in w.iter_mut().zip(c.eye.iter().chain(&c.target).chain([&c.fov])) {
        *slot = v.to_bits();
    }
    w[7] = c.at_ns as u64;
    for (slot, [lo, hi]) in w[8..14].iter_mut().zip(c.matrix.as_chunks::<2>().0) {
        *slot = u64::from(lo.to_bits()) | (u64::from(hi.to_bits()) << 32);
    }
    w[14] = c.matrix_ns as u64;
    w
}

fn camera_from_words(w: &[u64; LAST_WORDS]) -> Camera {
    let f = |i: usize| f64::from_bits(w[i]);
    Camera {
        eye: [f(0), f(1), f(2)],
        target: [f(3), f(4), f(5)],
        fov: f(6),
        at_ns: w[7] as i64,
        matrix: core::array::from_fn(|i| f32::from_bits((w[8 + i / 2] >> (32 * (i % 2))) as u32)),
        matrix_ns: w[14] as i64,
    }
}

/// Which way a mod's view looks.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Look {
    /// At its target point.
    #[default]
    Point,
    /// Along its yaw and pitch.
    Angles,
}

/// A view a mod sets in the game's place: worked out at the view site each time the game builds its view, so one
/// attached to Link follows him with no frame of delay.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct View {
    /// The eye, in metres, unless attached to Link.
    pub eye: [f64; 3],
    /// The point it looks at ([`Look::Point`]).
    pub target: [f64; 3],
    /// Radians; 0: the game's own.
    pub fov: f64,
    /// The eye is Link's feet plus [`View::offset`] turned by his facing.
    pub attach_player: bool,
    /// Metres from Link's feet when attached: x to his right, y up, z ahead.
    pub offset: [f64; 3],
    /// Which way it looks.
    pub look: Look,
    /// Degrees ([`Look::Angles`]): about +y from +z toward +x, as the actors' yaw.
    pub yaw: f64,
    /// Degrees up from level ([`Look::Angles`]).
    pub pitch: f64,
    /// When it began (the host's clock), for its blend in from the game's view.
    pub blend_start_ns: i64,
    /// How long the blend in lasts (ns); 0, none.
    pub blend_ns: i64,
    /// The projection's near plane, in metres; 0: the game's own.
    pub near: f64,
}

/// The view a mod set in the game's place, as the hooks read it.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
struct Override {
    on: bool,
    v: View,
}

/// A direction by yaw and pitch (degrees), the actors' way: (sin yaw cos pitch, sin pitch, cos yaw cos pitch).
fn direction(yaw: f64, pitch: f64) -> [f64; 3] {
    let (sy, cy) = yaw.to_radians().sin_cos();
    let (sp, cp) = pitch.to_radians().sin_cos();
    [sy * cp, sp, cy * cp]
}

/// Link's feet and facing (degrees, the actors' yaw) now, `None` while he is not in play or cannot be read. Bounded
/// reads, any thread.
fn link_now() -> Option<([f64; 3], f64)> {
    let actor = crate::player::actor()?;
    let pos = crate::player::pos(actor)?;
    let mut b = [0u8; 36];
    if !crate::mem::read_bytes(actor, crate::layout::actors::ROT.offset(), &mut b) {
        return None;
    }
    let rot: [f32; 9] =
        core::array::from_fn(|i| f32::from_le_bytes([b[4 * i], b[4 * i + 1], b[4 * i + 2], b[4 * i + 3]]));
    let a = crate::actors::rotation_to_angles(&rot)?;
    Some((pos.map(f64::from), a.yaw))
}

impl View {
    /// The eye and target this view has now, the game's being `game`: `None` when it has none (attached to Link while
    /// he is not in play, or an eye on its target), and the game's view is drawn.
    fn now(
        &self,
        game: ([f64; 3], [f64; 3]),
        now_ns: i64,
        link: impl FnOnce() -> Option<([f64; 3], f64)>,
    ) -> Option<([f64; 3], [f64; 3])> {
        let eye = if self.attach_player {
            let (feet, facing) = link()?;
            // (Link's right is minus the actors' x: the view looks along +z with +x on its left)
            let ahead = direction(facing, 0.0);
            let right = [-ahead[2], 0.0, ahead[0]];
            let [x, y, z] = self.offset;
            [feet[0] + right[0] * x + ahead[0] * z, feet[1] + y, feet[2] + right[2] * x + ahead[2] * z]
        } else {
            self.eye
        };
        let target = match self.look {
            Look::Point => self.target,
            Look::Angles => {
                let d = direction(self.yaw, self.pitch);
                [eye[0] + d[0], eye[1] + d[1], eye[2] + d[2]]
            }
        };
        if !eye.iter().chain(&target).all(|v| v.is_finite())
            || (0..3).map(|i| (eye[i] - target[i]).powi(2)).sum::<f64>() < 1e-6
        {
            return None;
        }
        if self.blend_ns <= 0 {
            return Some((eye, target));
        }
        // (smoothstep from the game's view to the rig's)
        #[allow(clippy::cast_precision_loss, reason = "a blend of at most seconds, in ns: exact enough")]
        let t = ((now_ns.saturating_sub(self.blend_start_ns)) as f64 / self.blend_ns as f64).clamp(0.0, 1.0);
        let s = t * t * (3.0 - 2.0 * t);
        let mix = |a: [f64; 3], b: [f64; 3]| core::array::from_fn(|i| a[i] + (b[i] - a[i]) * s);
        let (e, tg) = (mix(game.0, eye), mix(game.1, target));
        // (a blend through an eye on its target: the rig's own)
        if (0..3).map(|i| (e[i] - tg[i]).powi(2)).sum::<f64>() < 1e-6 { Some((eye, target)) } else { Some((e, tg)) }
    }
}

// (an override's words: on 0, the eye 1-3, the target 4-6, the fov 7, attached 8, the offset 9-11, look 12, yaw 13,
// pitch 14, the blend's start 15 and length 16, near 17)
fn override_to_words(o: &Override) -> [u64; SET_WORDS] {
    let v = &o.v;
    let mut w = [0u64; SET_WORDS];
    w[0] = u64::from(o.on);
    for (slot, x) in w[1..8].iter_mut().zip(v.eye.iter().chain(&v.target).chain([&v.fov])) {
        *slot = x.to_bits();
    }
    w[8] = u64::from(v.attach_player);
    for (slot, x) in w[9..12].iter_mut().zip(&v.offset) {
        *slot = x.to_bits();
    }
    w[12] = u64::from(v.look == Look::Angles);
    w[13] = v.yaw.to_bits();
    w[14] = v.pitch.to_bits();
    w[15] = v.blend_start_ns as u64;
    w[16] = v.blend_ns as u64;
    w[17] = v.near.to_bits();
    w
}

fn override_from_words(w: &[u64; SET_WORDS]) -> Override {
    let f = |i: usize| f64::from_bits(w[i]);
    Override {
        on: w[0] & 1 != 0,
        v: View {
            eye: [f(1), f(2), f(3)],
            target: [f(4), f(5), f(6)],
            fov: f(7),
            attach_player: w[8] & 1 != 0,
            offset: [f(9), f(10), f(11)],
            look: if w[12] & 1 != 0 { Look::Angles } else { Look::Point },
            yaw: f(13),
            pitch: f(14),
            blend_start_ns: w[15] as i64,
            blend_ns: w[16] as i64,
            near: f(17),
        },
    }
}

// ---- the service ----

/// The camera's shared state: the records, the watch and the one load each hook makes first.
struct Service {
    active: AtomicBool,
    set_on: AtomicBool,
    /// The watch's generation times 2, plus 1 while watching.
    watch: AtomicU32,
    last: Seq<LAST_WORDS>,
    set: Seq<SET_WORDS>,
    /// The projection whose near plane an override wrote (0: none), and the game's own near plane there (f32 bits),
    /// put back once no override sets one. Only the lens site writes them (one camera update at a time).
    near_projection: AtomicU64,
    near_game: AtomicU32,
}

static CAMERA: Service = Service::new();

/// A rig's near plane, the least and the most (metres).
pub const NEAR_RANGE: core::ops::RangeInclusive<f64> = 0.01..=10.0;

impl Service {
    const fn new() -> Self {
        Self {
            active: AtomicBool::new(false),
            set_on: AtomicBool::new(false),
            watch: AtomicU32::new(0),
            last: Seq::new(),
            set: Seq::new(),
            near_projection: AtomicU64::new(0),
            near_game: AtomicU32::new(0),
        }
    }

    fn update_active(&self) {
        let on = self.watch.load(Ordering::Relaxed) & 1 != 0 || self.set_on.load(Ordering::Relaxed);
        self.active.store(on, Ordering::Release);
    }

    fn active(&self) -> bool {
        // (a near plane still to put back keeps the lens site working after the override ends: the lens site alone
        // writes it, so the main thread's `active` never has to follow it)
        self.active.load(Ordering::Acquire) || self.near_projection.load(Ordering::Relaxed) != 0
    }

    fn watch(&self, on: bool) {
        let w = self.watch.load(Ordering::Relaxed);
        if on && w & 1 == 0 {
            // (a new watch: the matrix from before is no record, and a hook of the old watch writes nothing)
            let s = self.last.take(true).unwrap_or_default();
            let mut c = camera_from_words(&self.last.words_out());
            c.matrix_ns = 0;
            self.last.words_in(&camera_to_words(&c));
            self.watch.store((w | 1).wrapping_add(2), Ordering::Relaxed);
            self.last.give(s);
        } else if !on && w & 1 != 0 {
            self.watch.store(w & !1, Ordering::Relaxed);
        }
        self.update_active();
    }

    fn last(&self) -> Last {
        let Some(w) = self.last.copy() else { return Last::Torn };
        let c = camera_from_words(&w);
        if c.at_ns == 0 || host_sys::time::now_ns() - c.at_ns > LIVE_NS {
            return Last::NotLive;
        }
        Last::Live(c)
    }

    fn set(&self, view: Option<&View>) {
        let s = self.set.take(true).unwrap_or_default();
        let mut o = override_from_words(&self.set.words_out());
        o.on = view.is_some();
        if let Some(v) = view {
            o.v = *v;
        }
        self.set.words_in(&override_to_words(&o));
        self.set.give(s);
        self.set_on.store(o.on, Ordering::Relaxed);
        self.update_active();
    }

    /// The override, when one is on (a torn copy reads as none: the game's view this time).
    fn get_set(&self) -> Option<Override> {
        self.set.copy().map(|w| override_from_words(&w)).filter(|o| o.on)
    }

    /// The watch's word while watching.
    fn watched(&self) -> Option<u32> {
        let w = self.watch.load(Ordering::Acquire);
        (w & 1 != 0).then_some(w)
    }

    /// A hook's write of the record begun: taken when no other thread has it and the watch is still the one the hook
    /// looked at (`w`), the count and the record to change; `None` when not (the next build records it again).
    fn record_begin(&self, w: u32) -> Option<(u32, Camera)> {
        let s = self.last.take(false)?;
        if self.watch.load(Ordering::Relaxed) != w {
            // (watching ended, or a new watch began, since the hook looked)
            self.last.give(s);
            return None;
        }
        Some((s, camera_from_words(&self.last.words_out())))
    }

    fn record_end(&self, s: u32, c: &Camera) {
        self.last.words_in(&camera_to_words(c));
        self.last.give(s);
    }

    fn record(&self, w: u32, view: Option<([f64; 3], [f64; 3])>, angle: Option<f32>) {
        let Some((s, mut c)) = self.record_begin(w) else { return };
        if let Some((eye, target)) = view {
            c.eye = eye;
            c.target = target;
            c.at_ns = host_sys::time::now_ns();
        }
        if let Some(a) = angle {
            c.fov = f64::from(a);
        }
        self.record_end(s, &c);
    }

    fn view_hook(&self, eye: [f64; 3], target: [f64; 3]) -> Option<([f64; 3], [f64; 3])> {
        if !self.active() {
            return None;
        }
        let over = self.get_set().and_then(|o| o.v.now((eye, target), host_sys::time::now_ns(), link_now));
        if let Some(w) = self.watched() {
            // (with an override on, what the camera is now is the override's: the mods' camera state says so)
            self.record(w, Some(over.unwrap_or((eye, target))), None);
        }
        over
    }

    fn matrix_hook(&self, m: &[f32; 12]) {
        let Some(w) = self.watched() else { return };
        // (no matrix: a NaN or a stray value)
        if !m.iter().all(|v| v.abs() <= 1e7) {
            return;
        }
        let Some((s, mut c)) = self.record_begin(w) else { return };
        c.matrix = *m;
        c.matrix_ns = host_sys::time::now_ns();
        self.record_end(s, &c);
    }

    fn fov_hook(&self, angle: f32) -> Option<f32> {
        if !self.active() {
            return None;
        }
        let replaced = self.get_set().filter(|o| o.v.fov > 0.0).map(|o| o.v.fov as f32);
        if let Some(w) = self.watched() {
            self.record(w, None, Some(replaced.unwrap_or(angle)));
        }
        replaced
    }

    fn near_hook(&self, projection: u64) {
        if projection == 0 || !self.active() {
            return;
        }
        let want = self.get_set().map(|o| o.v.near).filter(|n| NEAR_RANGE.contains(n));
        let mut saved = self.near_projection.load(Ordering::Relaxed);
        if saved != 0 && saved != projection {
            // (another projection now, the old one perhaps freed with its camera: it is never written again)
            self.near_projection.store(0, Ordering::Relaxed);
            saved = 0;
        }
        let near = match want {
            Some(n) => {
                if saved == 0 {
                    let Some(game) = layout::PROJECTION_NEAR.read(projection).filter(|v| v.is_finite() && *v > 0.0)
                    else {
                        return;
                    };
                    self.near_game.store(game.to_bits(), Ordering::Relaxed);
                    self.near_projection.store(projection, Ordering::Relaxed);
                }
                n as f32
            }
            None if saved != 0 => {
                self.near_projection.store(0, Ordering::Relaxed);
                f32::from_bits(self.near_game.load(Ordering::Relaxed))
            }
            None => return,
        };
        put_near(projection, near);
    }
}

/// The near plane of a projection set to `near` (metres), and the projection made to build its matrix again, when it
/// is not that already.
fn put_near(projection: u64, near: f32) {
    if layout::PROJECTION_NEAR.read(projection) == Some(near) {
        return;
    }
    if layout::PROJECTION_NEAR.write(projection, near) {
        let _ = layout::PROJECTION_DIRTY.write(projection, 1);
    }
}

/// Records (`true`) or stops recording the views the game builds (`game_camera_watch`).
pub fn watch(on: bool) {
    CAMERA.watch(on);
}

/// The view as last built (`game_camera_last`): live while built within [`LIVE_NS`].
#[must_use]
pub fn last() -> Last {
    CAMERA.last()
}

/// The view the game builds from now on (`game_camera_set`): a mod's, worked out at each view build ([`View`]), or
/// with `None` the game's own.
pub fn set(view: Option<&View>) {
    CAMERA.set(view);
}

/// The free camera's view site's call, for camera zero's view (`game_camera_view_hook`): the game's eye and target
/// recorded when watched; the override's eye and target when one is on (the site then writes its matrix instead of
/// the game's), else `None`.
#[must_use]
pub fn view_hook(eye: [f64; 3], target: [f64; 3]) -> Option<([f64; 3], [f64; 3])> {
    CAMERA.view_hook(eye, target)
}

/// The lens site's call, for camera zero's projection outside events (`game_camera_fov_hook`): the angle (radians)
/// recorded when watched; the override's angle in its place when one is on with a field of view, else `None`.
#[must_use]
pub fn fov_hook(angle: f32) -> Option<f32> {
    CAMERA.fov_hook(angle)
}

/// The lens site's call for camera zero's projection outside events (`camera.lens`, after [`fov_hook`]),
/// `projection` the gameplay camera's perspective projection (the site's x20): an override's near plane written there
/// in place of the game's (the projection then builds its matrix again), and the game's own put back at the first
/// update with none. A projection other than the one written (a new camera) is never written back: its camera may be
/// gone.
pub fn near_hook(projection: u64) {
    CAMERA.near_hook(projection);
}

/// The free camera's view site's call once the view's matrix is written for the frame (`game_camera_matrix_hook`):
/// the 12 floats at the view's +8, recorded when watched (the mods' world roots and projections use them).
pub fn matrix_hook(m: &[f32; 12]) {
    CAMERA.matrix_hook(m);
}

/// Whether anything is watched or set (`game_camera_active`): the hooks' first look, one load.
#[must_use]
pub fn active() -> bool {
    CAMERA.active()
}

#[cfg(test)]
mod tests {
    use super::*;
    use host_sys::fake;

    const EYE: [f64; 3] = [1.0, 2.0, 3.0];
    const TARGET: [f64; 3] = [4.0, 5.0, 6.0];

    #[test]
    fn the_records_round_trip_through_their_words() {
        let mut c = Camera { eye: EYE, target: TARGET, fov: 0.9, at_ns: 77, matrix_ns: -3, ..Camera::default() };
        for (i, m) in c.matrix.iter_mut().enumerate() {
            *m = i as f32 * 0.5 - 2.0;
        }
        assert_eq!(camera_from_words(&camera_to_words(&c)), c);
        let v = View {
            eye: EYE,
            target: TARGET,
            fov: 1.2,
            attach_player: true,
            offset: [0.5, 1.5, -0.25],
            look: Look::Angles,
            yaw: -30.0,
            pitch: 12.5,
            blend_start_ns: 99,
            blend_ns: 150_000_000,
            near: 0.2,
        };
        let o = Override { on: true, v };
        assert_eq!(override_from_words(&override_to_words(&o)), o);
    }

    fn view(eye: [f64; 3], target: [f64; 3], fov: f64) -> View {
        View { eye, target, fov, ..View::default() }
    }

    fn near(a: [f64; 3], b: [f64; 3]) -> bool {
        (0..3).all(|i| (a[i] - b[i]).abs() < 1e-9)
    }

    #[test]
    fn a_rig_on_link_follows_his_feet_and_facing() {
        let rig = View { attach_player: true, offset: [1.0, 1.5, 2.0], look: Look::Angles, ..View::default() };
        let game = (EYE, TARGET);
        // (facing +z: ahead is +z and his right is -x, so 1 m right and 2 m ahead of (10, 0, 10))
        let (eye, target) = rig.now(game, 0, || Some(([10.0, 0.0, 10.0], 0.0))).expect("a view");
        assert!(near(eye, [9.0, 1.5, 12.0]), "{eye:?}");
        assert!(near(target, [9.0, 1.5, 13.0]), "yaw 0, pitch 0: one metre along +z: {target:?}");
        // (facing +x: ahead is +x and his right is +z)
        let (eye, _) = rig.now(game, 0, || Some(([0.0; 3], 90.0))).expect("a view");
        assert!(near(eye, [2.0, 1.5, 1.0]), "{eye:?}");
        assert_eq!(rig.now(game, 0, || None), None, "Link not in play: the game's view");
    }

    #[test]
    fn a_rig_looks_along_its_angles_or_at_its_point() {
        let mut rig = View { eye: [0.0; 3], look: Look::Angles, yaw: 90.0, pitch: 0.0, ..View::default() };
        let (_, t) = rig.now((EYE, TARGET), 0, || None).expect("a view");
        assert!(near(t, [1.0, 0.0, 0.0]), "yaw 90: toward +x: {t:?}");
        rig.pitch = 90.0;
        rig.yaw = 0.0;
        let (_, t) = rig.now((EYE, TARGET), 0, || None).expect("a view");
        assert!(near(t, [0.0, 1.0, 0.0]), "pitch up: {t:?}");
        rig.look = Look::Point;
        rig.target = [0.0, 0.0, 5.0];
        assert_eq!(rig.now((EYE, TARGET), 0, || None), Some(([0.0; 3], [0.0, 0.0, 5.0])));
        rig.target = rig.eye;
        assert_eq!(rig.now((EYE, TARGET), 0, || None), None, "an eye on its target: the game's view");
    }

    #[test]
    fn a_rig_blends_in_from_the_games_view() {
        let rig = View {
            eye: [10.0, 0.0, 0.0],
            target: [10.0, 0.0, 10.0],
            blend_start_ns: 1_000,
            blend_ns: 1_000,
            ..View::default()
        };
        let game = ([0.0; 3], [0.0, 0.0, 10.0]);
        assert_eq!(rig.now(game, 1_000, || None), Some(game), "at its start: the game's view");
        let (e, _) = rig.now(game, 1_500, || None).expect("a view");
        assert!(near(e, [5.0, 0.0, 0.0]), "half way, smoothstep 0.5: {e:?}");
        assert_eq!(rig.now(game, 9_000, || None), Some(([10.0, 0.0, 0.0], [10.0, 0.0, 10.0])), "done: the rig's");
        assert_eq!(rig.now(game, 0, || None), Some(game), "a clock before its start: the game's");
    }

    #[test]
    fn nothing_is_done_while_nothing_is_watched_or_set() {
        fake::reset();
        let s = Service::new();
        assert!(!s.active());
        assert_eq!(s.view_hook(EYE, TARGET), None);
        assert_eq!(s.fov_hook(1.0), None);
        assert_eq!(s.last(), Last::NotLive, "never built");
    }

    #[test]
    fn a_watched_view_is_live_for_a_quarter_second() {
        fake::reset();
        fake::set_now(1_000);
        let s = Service::new();
        s.watch(true);
        assert!(s.active());
        assert_eq!(s.view_hook(EYE, TARGET), None, "no override: the game's own view");
        assert_eq!(s.fov_hook(0.8), None);
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!((c.eye, c.target, c.at_ns), (EYE, TARGET, 1_000));
        assert_eq!(c.fov(), Some(f64::from(0.8f32)));
        assert_eq!(c.matrix(), None, "no matrix yet");
        fake::advance(LIVE_NS + 1);
        assert_eq!(s.last(), Last::NotLive);
        s.watch(false);
        assert!(!s.active());
    }

    #[test]
    fn an_override_replaces_the_view_and_is_what_is_recorded() {
        fake::reset();
        fake::set_now(5);
        let s = Service::new();
        s.set(Some(&view([9.0; 3], [8.0; 3], 0.0)));
        assert!(s.active(), "an override alone makes the hooks work");
        assert_eq!(s.view_hook(EYE, TARGET), Some(([9.0; 3], [8.0; 3])));
        assert_eq!(s.fov_hook(0.7), None, "no field of view: the game's angle");
        s.watch(true);
        s.set(Some(&view([9.0; 3], [8.0; 3], 1.5)));
        assert_eq!(s.fov_hook(0.7), Some(1.5));
        assert_eq!(s.view_hook(EYE, TARGET), Some(([9.0; 3], [8.0; 3])));
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!((c.eye, c.fov), ([9.0; 3], 1.5), "the override's view is the camera now");
        s.set(None);
        assert_eq!(s.view_hook(EYE, TARGET), None);
    }

    #[test]
    fn a_matrix_is_recorded_unless_stray_and_a_new_watch_forgets_it() {
        fake::reset();
        fake::set_now(10);
        let s = Service::new();
        let mut m = [0.25f32; 12];
        s.matrix_hook(&m);
        s.watch(true);
        let _ = s.view_hook(EYE, TARGET);
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!(c.matrix(), None, "not watched when it came");
        m[3] = f32::NAN;
        s.matrix_hook(&m);
        m[3] = 2e7;
        s.matrix_hook(&m);
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!(c.matrix(), None, "a NaN or a stray value is no matrix");
        m[3] = 1.0;
        s.matrix_hook(&m);
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!(c.matrix(), Some(&m));
        s.watch(false);
        s.watch(true);
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!(c.matrix(), None, "a new watch drops the old matrix");
    }

    #[test]
    fn a_hook_of_an_old_watch_writes_nothing() {
        fake::reset();
        fake::set_now(10);
        let s = Service::new();
        s.watch(true);
        let old = s.watched().unwrap();
        s.watch(false);
        s.watch(true);
        // (a hook that looked before the new watch began, writing after it)
        s.record(old, Some((EYE, TARGET)), None);
        assert_eq!(s.last(), Last::NotLive, "nothing recorded for the old watch");
        let now = s.watched().unwrap();
        s.record(now, Some((EYE, TARGET)), None);
        assert!(matches!(s.last(), Last::Live(_)));
    }

    fn near_of(projection: u64) -> f32 {
        let b = fake::read(projection + layout::PROJECTION_NEAR.offset(), 4);
        f32::from_le_bytes([b[0], b[1], b[2], b[3]])
    }

    fn dirty_of(projection: u64) -> u8 {
        fake::read(projection + layout::PROJECTION_DIRTY.offset(), 1)[0]
    }

    #[test]
    fn a_rigs_near_plane_is_written_and_the_games_put_back() {
        fake::reset();
        let (proj, other) = (0x9000_0000, 0x9000_1000);
        fake::map(proj, 0x100);
        fake::map(other, 0x100);
        for p in [proj, other] {
            fake::write(p + layout::PROJECTION_NEAR.offset(), &0.5f32.to_le_bytes());
        }
        let s = Service::new();
        s.near_hook(proj);
        assert_eq!((near_of(proj), dirty_of(proj)), (0.5, 0), "no mod: the game's untouched");
        s.set(Some(&View { near: 0.05, ..view(EYE, TARGET, 0.0) }));
        s.near_hook(proj);
        assert_eq!((near_of(proj), dirty_of(proj)), (0.05, 1), "the rig's, and the matrix built again");
        fake::write(proj + layout::PROJECTION_DIRTY.offset(), &[0]);
        s.near_hook(proj);
        assert_eq!(dirty_of(proj), 0, "unchanged: not made dirty again");
        s.set(Some(&view(EYE, TARGET, 0.0)));
        assert!(s.active(), "the game's near plane still to put back");
        s.near_hook(proj);
        assert_eq!((near_of(proj), dirty_of(proj)), (0.5, 1), "no near plane in the rig: the game's back");
        s.set(None);
        assert!(!s.active(), "nothing left to do");
        s.set(Some(&View { near: 0.05, ..view(EYE, TARGET, 0.0) }));
        s.near_hook(proj);
        s.near_hook(other);
        assert_eq!(near_of(other), 0.05, "a new camera's projection takes the rig's");
        s.set(None);
        s.near_hook(other);
        assert_eq!((near_of(proj), near_of(other)), (0.05, 0.5), "only the projection last written is put back");
        s.set(Some(&View { near: 50.0, ..view(EYE, TARGET, 0.0) }));
        s.near_hook(other);
        assert_eq!(near_of(other), 0.5, "a near plane out of range is none");
    }

    #[test]
    fn a_record_another_thread_holds_is_skipped_and_a_torn_one_not_read() {
        fake::reset();
        let s = Service::new();
        s.watch(true);
        let w = s.watched().unwrap();
        let held = s.last.take(false).unwrap();
        assert_eq!(s.record_begin(w), None, "a hook skips a record being written");
        assert_eq!(s.last(), Last::Torn, "a reader sees only odd counts: torn");
        s.last.give(held);
        assert!(s.record_begin(w).is_some());
    }
}
