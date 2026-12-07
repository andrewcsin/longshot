//! A model's whole skeletal animation pass (`kernels/anim_pass.c`): `f_802c7420`, a whole function hooked at its
//! entry, behind its own switch `HOS_NATIVE_ANIMATION_PASS`. Its arguments: the model (x0), the source of its object
//! bindings (x1), the passes asked for (the low 32 bits of x2). It brings the model's bound skeletons up to their
//! clips' clocks (each clip's curves sampled, the layers blended, the bones' local matrices built or scattered) and
//! services the secondary and material records; it returns nothing, and the scratch registers and flags it leaves are
//! read by no caller (docs/dev/reference/native-animation/pass/). The kernel does the curves, blends, rows and bone
//! matrices itself: when the pass answers, their own hooks inside the routine are not reached; when it declines, the
//! lifted pass runs and they apply as they would.
//!
//! The kernel fetches guest memory in bulk and hands back a finished answer:
//!
//! - **view** ([`view`]), its one request: the host pointer of a guest range's own bytes (in the window, outside the
//!   routine's stack frames), with no copy. The kernel asks for whole spans (a page, an array), a few a pass, only on
//!   pages the pass reads or writes (its interface; the offline proof compares the pages), and only reads through
//!   them. The game's image it reads in place, with no request.
//! - **the store and the run list** ([`Answer`]): the thread lends the kernel 1 MiB of private storage, where it keeps
//!   its own copy of what the pass changes, and a list it fills with the runs of bytes the pass writes (a guest
//!   address, a length, the bytes in the store). Nothing the kernel does before it returns reaches the game.
//!
//! An answer's list is checked whole before anything is stored (each run's bytes in the store, its range in the
//! window, outside the game's image and the routine's stack frames); then each run is stored, and each page's span of
//! them marked for the renderer's write watch: exactly the bytes the pass writes. A decline, or a list that fails the
//! check, publishes nothing: the lifted pass runs on the memory as it was. A model whose pass declined runs lifted
//! without the kernel for its next seven calls ([`again`]), so a decline that stays with a model costs its kernel's
//! work once in eight calls.

use core::cell::{Cell, RefCell};
use core::ffi::{c_int, c_void};
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::mem::mark;

use crate::Mode;
use crate::ffi::{self, PASS_MAX_RUNS, PASS_STORE_BYTES, PassCall, PassRun};
use crate::layout::{
    ACCUMULATOR, BIND_CELLS, BINDINGS_X, CACHE_BYTES, CLIP_CACHE, CLIP_CLOCK, CLIP_HEADER, CLIP_HEADERS, CLIP_RESULT,
    CLIP_RESULT_COUNT, CLIP_RESULTS, HEADER_CURVE_COUNT, LAYER, LAYER_CLIP, LAYER_FLAGS, MATERIAL, MATERIAL_FLAGS,
    MODEL_STATE, MODEL_X, OBJ_SKELETON, OBJ_STATUS, OUTPUT, OUTPUT_BODY, PASS_FN, PASS_FRAME, PASS_LIBRARY, PASSES_X,
    POSE_COUNT, POSE_FLAGS, POSE_RECORDS, SECONDARY, SECONDARY_FLAGS, SKEL_BONES, SKEL_OUTPUT, STATE_GROUPS,
    STATE_LAYER_ARRAY, STATE_LAYERS, STATE_MATERIAL, STATE_MATERIAL_ARRAY, STATE_PENDING, STATE_POSE, STATE_SECONDARY,
    STATE_SECONDARY_ARRAY, STATE_SELECTED_GROUP, STATE_SELECTED_LAYER, STATE_SELECTED_OBJECT,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Region, Ret, Whole, peek};

/// The pass kernel on its call: 1 done, the answer's runs counted in the second argument (else `why` says why).
pub(crate) type Kernel = fn(&PassCall, &mut u32, &mut c_int) -> c_int;

/// `kernels/anim_pass.c`'s.
pub(crate) fn real_kernel(call: &PassCall, runs: &mut u32, why: &mut c_int) -> c_int {
    // SAFETY: the kernel reaches guest memory only through the call's view service, which checks every range, and
    // the image the call names; it writes only the call's store and run list, its own memory, `runs` and `why`.
    unsafe { ffi::anim_model_pass(call, runs, why) }
}

#[cfg(test)]
thread_local! {
    pub(crate) static KERNEL: Cell<Kernel> = const { Cell::new(real_kernel) };
}

fn kernel() -> Kernel {
    #[cfg(test)]
    {
        KERNEL.get()
    }
    #[cfg(not(test))]
    {
        real_kernel
    }
}

// ---- the call's answer: the kernel's private storage and its run list ----

/// A page of the store (the kernel is promised storage aligned to 4096).
#[repr(C, align(4096))]
#[derive(Clone, Copy)]
struct StorePage([u8; 4096]);

/// A thread's storage for one call of the pass: lent to the kernel while it runs, read by the hook once it returned.
pub(crate) struct Answer {
    /// The kernel's private storage (`ANIM_PASS_STORE_BYTES`): the bytes of the answer's runs lie in it.
    store: Box<[StorePage]>,
    /// The run list the kernel fills, and how many runs the last answer holds (none after a decline).
    runs: Box<[PassRun]>,
    count: usize,
    /// Each run's host pointer, resolved when the list was checked.
    dst: Vec<*mut u8>,
    /// The game's loaded image and its main module (start, end), read at the call's start: no run may lie there.
    image: [(u64, u64); 2],
    /// The ranges the last answer stored (the proof's and the tests' look at the bytes the hook wrote).
    #[cfg(any(test, feature = "fake"))]
    stored: Vec<(u64, u64)>,
}

impl Answer {
    fn new() -> Self {
        Self {
            store: vec![StorePage([0; 4096]); PASS_STORE_BYTES / 4096].into(),
            runs: vec![PassRun { at: 0, bytes: core::ptr::null(), n: 0 }; PASS_MAX_RUNS].into(),
            count: 0,
            dst: Vec::with_capacity(PASS_MAX_RUNS),
            image: [(0, 0); 2],
            #[cfg(any(test, feature = "fake"))]
            stored: Vec::new(),
        }
    }

    /// A call's start: no answer.
    fn begin(&mut self) {
        self.count = 0;
        let (base, end) = host_sys::info::image_span();
        let main = host_sys::info::main_image();
        self.image = [(base, end), (main.base, main.base.wrapping_add(main.size))];
        #[cfg(any(test, feature = "fake"))]
        self.stored.clear();
    }

    /// Whether any byte of `[a, a + n)` lies in the game's loaded image or its main module.
    #[inline]
    fn in_image(&self, a: u64, n: u64) -> bool {
        self.image.iter().any(|&(lo, hi)| hi > lo && native_hook::mem::overlaps(a, n, lo, hi - lo))
    }

    /// The kernel's list of `n` runs checked whole, before anything is stored: no more runs than the list holds; each
    /// run at least a byte, its bytes inside the store, its guest range in the window (no wrap), outside the game's
    /// image and the routine's stack frames. `false` (no answer: nothing is published) when any run fails.
    ///
    /// Most runs follow one another on a page: a page that passes the same test whole is remembered, and the next
    /// runs inside it take their pointers from it.
    fn accept(&mut self, n: u32) -> bool {
        let n = n as usize;
        if n > PASS_MAX_RUNS {
            return false;
        }
        let store = self.store.as_ptr() as usize;
        self.dst.clear();
        // (the page last accepted whole, by number, and its host pointer; no page has this number)
        let (mut page, mut base): (u64, *mut u8) = (u64::MAX, core::ptr::null_mut());
        for r in &self.runs[..n] {
            let len = u64::from(r.n);
            let off = (r.bytes as usize).wrapping_sub(store);
            if len == 0 || off >= PASS_STORE_BYTES || r.n as usize > PASS_STORE_BYTES - off {
                return false;
            }
            let last = r.at.wrapping_add(len - 1);
            if r.at >> 12 == page && last >> 12 == page {
                // SAFETY: the run lies inside the page `base` is the host pointer of (4096 bytes, accepted whole).
                self.dst.push(unsafe { base.add((r.at & 0xfff) as usize) });
                continue;
            }
            if self.in_image(r.at, len) {
                return false;
            }
            let Some(p) = crate::guest(r.at, len) else { return false };
            self.dst.push(p);
            let start = r.at & !0xfff;
            if last >> 12 == r.at >> 12
                && !self.in_image(start, 4096)
                && let Some(b) = crate::guest(start, 4096)
            {
                (page, base) = (r.at >> 12, b);
            }
        }
        self.count = n;
        true
    }

    /// Each run of bytes the answer writes, in the kernel's order: its guest address and its bytes.
    fn each(&self, mut f: impl FnMut(u64, &[u8])) {
        for r in &self.runs[..self.count] {
            // SAFETY: `accept` held the run's `n` bytes inside the store, which nothing writes since the kernel
            // returned.
            f(r.at, unsafe { core::slice::from_raw_parts(r.bytes, r.n as usize) });
        }
    }

    /// The answer published: each run stored, and each page's span of them marked for the write watch (runs that
    /// follow one another on a page are marked together, from the first's start to the last's end: the same page).
    fn publish(&mut self) {
        let mut span: Option<(u64, u64)> = None;
        for (r, &p) in self.runs[..self.count].iter().zip(&self.dst) {
            let n = r.n as usize;
            // SAFETY: `p` is the host pointer of the run's n guest bytes and `r.bytes` its n bytes in the store
            // (`accept`), apart.
            unsafe { copy(p, r.bytes, n) };
            #[cfg(any(test, feature = "fake"))]
            self.stored.push((r.at, u64::from(r.n)));
            let (a, e) = (r.at, r.at + u64::from(r.n));
            span = match span {
                Some((lo, hi)) if (lo >> 12) == (a >> 12) && (a >> 12) == ((e - 1) >> 12) => {
                    Some((lo.min(a), hi.max(e)))
                }
                old => {
                    if let Some((lo, hi)) = old {
                        mark(lo, hi - lo);
                    }
                    Some((a, e))
                }
            };
        }
        if let Some((lo, hi)) = span {
            mark(lo, hi - lo);
        }
    }
}

/// `n` bytes copied from `s` to `d` (apart), the short runs the pass writes inline rather than through `memcpy`.
///
/// # Safety
///
/// `s` readable and `d` writable for `n` bytes, apart.
#[inline(always)]
unsafe fn copy(d: *mut u8, s: *const u8, n: usize) {
    // SAFETY (each arm): the caller's: n bytes at s and at d; unaligned reads and writes of the widths inside them.
    unsafe {
        if n >= 16 {
            let mut i = 0;
            while i + 16 <= n {
                d.add(i).cast::<u128>().write_unaligned(s.add(i).cast::<u128>().read_unaligned());
                i += 16;
            }
            if i < n {
                d.add(n - 16).cast::<u128>().write_unaligned(s.add(n - 16).cast::<u128>().read_unaligned());
            }
        } else if n >= 8 {
            let (x, y) = (s.cast::<u64>().read_unaligned(), s.add(n - 8).cast::<u64>().read_unaligned());
            d.cast::<u64>().write_unaligned(x);
            d.add(n - 8).cast::<u64>().write_unaligned(y);
        } else if n >= 4 {
            let (x, y) = (s.cast::<u32>().read_unaligned(), s.add(n - 4).cast::<u32>().read_unaligned());
            d.cast::<u32>().write_unaligned(x);
            d.add(n - 4).cast::<u32>().write_unaligned(y);
        } else {
            for i in 0..n {
                d.add(i).write(s.add(i).read());
            }
        }
    }
}

// ---- the passes declined lately ----

/// A model, its bindings' source and its passes: a pass's call, as remembered.
type Key = (u64, u64, u32);

/// The models a thread remembers (a power of two).
const MEMO: usize = 64;
/// A model whose pass declined runs lifted without the kernel for this many calls, then is tried again.
const SKIP: u8 = 7;
/// The kernel's reasons that may pass with the call that met them (the lifted pass binds the layer again; the class
/// guard initialises once; a value outside the kernel's class is the frame's data), so the model is tried again at its
/// next call. The others (game code to call, a mode, a range, two roles over each other, room, the build) stay with
/// the model.
const TRANSIENT: [c_int; 3] = [8, 4, 6];

thread_local! {
    /// The models whose last pass declined on this thread, by model, with the calls left before the kernel tries again.
    static DECLINED: RefCell<[(Key, u8); MEMO]> = const { RefCell::new([((0, 0, 0), 0); MEMO]) };
}

fn memo_slot(k: Key) -> usize {
    (k.0.wrapping_mul(0x9e37_79b9_7f4a_7c15) >> 58) as usize & (MEMO - 1)
}

/// Whether this call of a model whose last pass declined runs lifted at once (its kernel not run): every call but each
/// 8th, which tries the kernel again.
fn again(k: Key) -> bool {
    DECLINED.with_borrow_mut(|m| {
        let e = &mut m[memo_slot(k)];
        if e.0 == k && e.1 > 0 {
            e.1 -= 1;
            return true;
        }
        false
    })
}

/// The kernel's outcome on a model: declined (not for a passing reason), it is skipped for its next calls; answered,
/// forgotten.
fn remember(k: Key, declined: bool) {
    DECLINED.with_borrow_mut(|m| {
        let e = &mut m[memo_slot(k)];
        if declined {
            *e = (k, SKIP);
        } else if e.0 == k {
            *e = ((0, 0, 0), 0);
        }
    });
}

/// (the offline proof's and the tests') The models remembered as declined, forgotten.
#[cfg(any(test, feature = "fake"))]
pub(crate) fn forget_declined() {
    DECLINED.with_borrow_mut(|m| *m = [((0, 0, 0), 0); MEMO]);
}

thread_local! {
    static ANSWER: RefCell<Answer> = RefCell::new(Answer::new());
    static INSIDE: Cell<bool> = const { Cell::new(false) };
    /// Whether the kernel is running on this thread (its views are served only then).
    static RUNNING: Cell<bool> = const { Cell::new(false) };
    /// The ranges the last call's kernel viewed (the proof's and the tests' look at the pages the hook read).
    #[cfg(any(test, feature = "fake"))]
    static VIEWED: RefCell<Vec<(u64, u64)>> = const { RefCell::new(Vec::new()) };
}

/// The kernel's `view`: the host pointer of the guest bytes `[a, a + n)` themselves, to read (in the window, outside
/// the routine's stack frames: [`crate::guest`]), or null (the kernel declines). One check and one pointer, whatever
/// the span's length; nothing is copied or kept.
extern "C" fn view(a: u64, n: u64) -> *const c_void {
    if n == 0 || !RUNNING.get() {
        return core::ptr::null();
    }
    let Some(p) = crate::guest(a, n) else { return core::ptr::null() };
    #[cfg(any(test, feature = "fake"))]
    VIEWED.with_borrow_mut(|v| v.push((a, n)));
    p.cast_const().cast()
}

/// `f_802c7420`.
pub(crate) struct Pass;

impl Whole for Pass {
    const PIECE: Piece = Piece::Pass;
    const FN: u64 = PASS_FN;
    const RET: Ret = Ret::Dead;
    const FRAME: u64 = PASS_FRAME;
    fn code() -> Option<&'static native_hook::Stock> {
        Some(&crate::layout::PASS_CODE)
    }
    type Staged = Answer;
    fn staged() -> &'static LocalKey<RefCell<Answer>> {
        &ANSWER
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx, s: &mut Answer) -> Result<(), Reason> {
        s.begin();
        #[cfg(any(test, feature = "fake"))]
        VIEWED.with_borrow_mut(Vec::clear);
        // (the image in place, when its span is one range of the window; else the kernel is told of none)
        let (base, end) = s.image[0];
        let image = if end > base { native_hook::mem::host(base, end - base) } else { None };
        let call = PassCall {
            model: c.x[MODEL_X],
            bindings: c.x[BINDINGS_X],
            passes: c.x[PASSES_X] as u32,
            fz: crate::fz(c.fpcr),
            library: &raw const PASS_LIBRARY,
            view,
            image: image.map_or(core::ptr::null(), <*mut u8>::cast_const),
            image_base: if image.is_some() { base } else { 0 },
            image_bytes: if image.is_some() { end - base } else { 0 },
            store: s.store.as_mut_ptr().cast(),
            runs: s.runs.as_mut_ptr(),
        };
        // (check mode runs the kernel on every call: it is what is compared)
        let memo = crate::pass_mode() == Mode::On;
        let key = (call.model, call.bindings, call.passes);
        if memo && again(key) {
            return Err(Reason::Again);
        }
        RUNNING.set(true);
        let (mut listed, mut why): (u32, c_int) = (0, 0);
        // (at the float control its proof had: native_hook::fp)
        let done = native_hook::fp::at_default(|| kernel()(&call, &mut listed, &mut why));
        RUNNING.set(false);
        // (the whole list checked here, while the routine's frame is set: nothing is stored yet)
        let accepted = done != 0 && s.accept(listed);
        if memo {
            remember(key, if done == 0 { !TRANSIENT.contains(&why) } else { !accepted });
        }
        if done == 0 {
            return Err(Reason::Kernel(why));
        }
        if !accepted {
            return Err(Reason::Output);
        }
        Ok(())
    }
    fn writes(s: &Answer, f: &mut dyn FnMut(u64, &[u8])) {
        s.each(f);
    }
    fn outputs(_: &Answer, _: &mut dyn FnMut(u64, u64)) {
        // (every run was accepted in `answer`, by the same test as `crate::store`'s)
    }
    fn publish(s: &mut Answer) {
        s.publish();
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        destinations(entry.x[MODEL_X], entry.x[BINDINGS_X], entry.x[PASSES_X] as u32)
    }
    fn mode_at_call() -> Mode {
        crate::pass_mode_at_call()
    }
    fn ab_off() -> bool {
        crate::pass_ab_off()
    }
}

/// The most groups, layers, records and bones check mode follows (the kernel answers none past them).
const MAX_FOLLOWED: u64 = 1024;

/// The regions the pass may write, from the model's graph at entry (SPEC.md): the selection fields and the pose header
/// it sets; every layer's flags, clip clock, curve cache records and results; each bound object's status, its
/// skeleton's output records (their header words and bodies) and the pose's accumulators; the pending count, and the
/// secondary and material records' flags.
fn destinations(model: u64, bind: u64, passes: u32) -> Vec<Region> {
    let u64_at = |a: u64| peek::<8>(a).map(u64::from_le_bytes);
    let u32_at = |a: u64| peek::<4>(a).map(u32::from_le_bytes);
    let u16_at = |a: u64| peek::<2>(a).map(u16::from_le_bytes);
    let mut v = Vec::new();
    let Some(st) = u64_at(model.wrapping_add(MODEL_STATE)).filter(|&s| s != 0) else { return v };
    let mut add = |at: u64, n: u64, what: &'static str| v.push(Region { at, n: n as usize, what, unit: 0 });
    let f = |o: u64| st.wrapping_add(o);
    let count = |o: u64| u32_at(f(o)).map_or(0, |n| u64::from(n).min(MAX_FOLLOWED));
    if passes & 1 != 0 {
        add(f(STATE_SELECTED_OBJECT), 8, "the selected object");
        add(f(STATE_SELECTED_GROUP), 2, "the selected group");
        add(f(STATE_SELECTED_LAYER), 2, "the selected layer");
        let pose = f(STATE_POSE);
        add(pose.wrapping_add(POSE_COUNT), 2, "the pose's count");
        add(pose.wrapping_add(POSE_FLAGS), 4, "the pose's flags");
        if let Some(layers) = u64_at(f(STATE_LAYER_ARRAY)) {
            for i in 0..count(STATE_LAYERS) {
                let layer = layers.wrapping_add(LAYER * i);
                let clip = layer.wrapping_add(LAYER_CLIP);
                add(layer.wrapping_add(LAYER_FLAGS), 2, "a layer's flags");
                add(clip.wrapping_add(CLIP_CLOCK), 4, "a clip's last sampled clock");
                let n = u16_at(clip.wrapping_add(CLIP_RESULT_COUNT)).map_or(0, u64::from);
                if let Some(res) = u64_at(clip.wrapping_add(CLIP_RESULTS)) {
                    add(res, CLIP_RESULT * n, "a clip's results");
                }
                let heads = u64_at(clip.wrapping_add(CLIP_HEADERS));
                let curves: Option<u64> = heads.and_then(|h| {
                    (0..n)
                        .map(|k| peek::<1>(h.wrapping_add(CLIP_HEADER * k + HEADER_CURVE_COUNT)))
                        .try_fold(0u64, |t, c| c.map(|[c]| t + u64::from(c)))
                });
                if let (Some(cache), Some(total)) = (u64_at(clip.wrapping_add(CLIP_CACHE)), curves) {
                    add(cache, CACHE_BYTES * total, "a clip's curve cache records");
                }
            }
        }
        let mut bones = u16_at(pose.wrapping_add(POSE_COUNT)).map_or(0, u64::from);
        if let Some(cells) = u64_at(bind.wrapping_add(BIND_CELLS)) {
            for g in 0..count(STATE_GROUPS) {
                let Some(obj) = u64_at(cells.wrapping_add(8 * g)).and_then(u64_at).filter(|&o| o != 0) else {
                    continue;
                };
                add(obj.wrapping_add(OBJ_STATUS), 2, "an object's status");
                let Some(skel) = u64_at(obj.wrapping_add(OBJ_SKELETON)) else { continue };
                let n = u16_at(skel.wrapping_add(SKEL_BONES)).map_or(0, u64::from);
                bones = bones.max(n);
                if let Some(out) = u64_at(skel.wrapping_add(SKEL_OUTPUT)) {
                    for i in 0..n {
                        let at = out.wrapping_add(OUTPUT * i);
                        add(at, 4, "an output bone's header word");
                        add(at.wrapping_add(OUTPUT_BODY), OUTPUT - OUTPUT_BODY, "an output bone's body");
                    }
                }
            }
        }
        if let Some(recs) = u64_at(pose.wrapping_add(POSE_RECORDS)) {
            add(recs, ACCUMULATOR * bones, "the pose's accumulators");
        }
    }
    if passes & 2 != 0 {
        add(f(STATE_PENDING), 1, "the pending count");
        if let Some(recs) = u64_at(f(STATE_SECONDARY_ARRAY)) {
            for i in 0..count(STATE_SECONDARY) {
                add(recs.wrapping_add(SECONDARY * i + SECONDARY_FLAGS), 2, "a secondary record's flags");
            }
        }
    }
    if passes & 4 != 0
        && let Some(recs) = u64_at(f(STATE_MATERIAL_ARRAY))
    {
        for i in 0..count(STATE_MATERIAL) {
            add(recs.wrapping_add(MATERIAL * i + MATERIAL_FLAGS), 2, "a material record's flags");
        }
    }
    v
}

/// The guest ranges the last call on this thread viewed (the tests' and the offline proof's look at the pages the hook
/// read).
#[cfg(any(test, feature = "fake"))]
pub(crate) fn last_reads() -> Vec<(u64, u64)> {
    VIEWED.with_borrow(Clone::clone)
}

/// The last call on this thread's requests and its list: views, runs listed (none when it declined).
#[cfg(any(test, feature = "fake"))]
pub(crate) fn last_requests() -> (usize, usize) {
    (VIEWED.with_borrow(Vec::len), ANSWER.with_borrow(|s| s.count))
}

/// The guest ranges the last call on this thread wrote (none when it declined).
#[cfg(any(test, feature = "fake"))]
pub(crate) fn last_writes() -> Vec<(u64, u64)> {
    ANSWER.with_borrow(|s| s.stored.clone())
}

/// `animation.pass` (entry, can return), first in `f_802c7420`.
pub(crate) fn on_pass(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Pass>(cx)
}
