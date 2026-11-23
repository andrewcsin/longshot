//! The gameplay camera, for mods: its view as the game last built it, and a view a mod sets in its place.
//!
//! The game's half runs where the free camera and the field-of-view setting already sit: the free camera's view site
//! (camera zero's view, after the game's own camera update) calls [`view_hook`] and, once the frame's view matrix is
//! written, [`matrix_hook`]; the lens site (the projection's vertical angle) calls [`fov_hook`]. The mod API reads and
//! sets the camera at the acquire phase ([`watch`], [`last`], [`set`]). docs/dev/reference/camera.md has the whole.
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
//! With nothing watched or overridden (no mod uses the camera), each hook costs one load ([`active`]).

use core::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering, fence};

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
const SET_WORDS: usize = 8;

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
    for (slot, pair) in w[8..14].iter_mut().zip(c.matrix.chunks_exact(2)) {
        *slot = u64::from(pair[0].to_bits()) | (u64::from(pair[1].to_bits()) << 32);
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

/// The view a mod set in the game's place.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
struct Override {
    on: bool,
    eye: [f64; 3],
    target: [f64; 3],
    /// radians; 0: the game's own
    fov: f64,
}

// (an override's words: on 0, the eye 1-3, the target 4-6, the fov 7)
fn override_to_words(o: &Override) -> [u64; SET_WORDS] {
    let mut w = [0u64; SET_WORDS];
    w[0] = u64::from(o.on);
    for (slot, v) in w[1..].iter_mut().zip(o.eye.iter().chain(&o.target).chain([&o.fov])) {
        *slot = v.to_bits();
    }
    w
}

fn override_from_words(w: &[u64; SET_WORDS]) -> Override {
    let f = |i: usize| f64::from_bits(w[i]);
    Override { on: w[0] & 1 != 0, eye: [f(1), f(2), f(3)], target: [f(4), f(5), f(6)], fov: f(7) }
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
}

static CAMERA: Service = Service::new();

impl Service {
    const fn new() -> Self {
        Self {
            active: AtomicBool::new(false),
            set_on: AtomicBool::new(false),
            watch: AtomicU32::new(0),
            last: Seq::new(),
            set: Seq::new(),
        }
    }

    fn update_active(&self) {
        let on = self.watch.load(Ordering::Relaxed) & 1 != 0 || self.set_on.load(Ordering::Relaxed);
        self.active.store(on, Ordering::Release);
    }

    fn active(&self) -> bool {
        self.active.load(Ordering::Acquire)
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

    fn set(&self, on: bool, eye: [f64; 3], target: [f64; 3], fov: f64) {
        let s = self.set.take(true).unwrap_or_default();
        let mut v = override_from_words(&self.set.words_out());
        v.on = on;
        if on {
            v.eye = eye;
            v.target = target;
            v.fov = fov;
        }
        self.set.words_in(&override_to_words(&v));
        self.set.give(s);
        self.set_on.store(on, Ordering::Relaxed);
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
        let over = self.get_set().map(|o| (o.eye, o.target));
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
        let replaced = self.get_set().filter(|o| o.fov > 0.0).map(|o| o.fov as f32);
        if let Some(w) = self.watched() {
            self.record(w, None, Some(replaced.unwrap_or(angle)));
        }
        replaced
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

/// The view the game builds from now on (`game_camera_set`): when `on`, from `eye` to `target`, `fov` radians (0:
/// the game's own angle); when off, the game's own view.
pub fn set(on: bool, eye: [f64; 3], target: [f64; 3], fov: f64) {
    CAMERA.set(on, eye, target, fov);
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
        let o = Override { on: true, eye: EYE, target: TARGET, fov: 1.2 };
        assert_eq!(override_from_words(&override_to_words(&o)), o);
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
        s.set(true, [9.0; 3], [8.0; 3], 0.0);
        assert!(s.active(), "an override alone makes the hooks work");
        assert_eq!(s.view_hook(EYE, TARGET), Some(([9.0; 3], [8.0; 3])));
        assert_eq!(s.fov_hook(0.7), None, "no field of view: the game's angle");
        s.watch(true);
        s.set(true, [9.0; 3], [8.0; 3], 1.5);
        assert_eq!(s.fov_hook(0.7), Some(1.5));
        assert_eq!(s.view_hook(EYE, TARGET), Some(([9.0; 3], [8.0; 3])));
        let Last::Live(c) = s.last() else { panic!("live") };
        assert_eq!((c.eye, c.fov), ([9.0; 3], 1.5), "the override's view is the camera now");
        s.set(false, EYE, TARGET, 0.0);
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
