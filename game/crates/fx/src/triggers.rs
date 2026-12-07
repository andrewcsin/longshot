//! The two trigger routines' hooks, at their entry (`entry` sites that can return): the effect link's emitter axes
//! (`f_8012ba70`, wired) and a sound's angle fraction (`f_806fe5f0`, unwired: its hook is installed nowhere). Neither
//! routine calls anything, takes a lock, or starts, stops or queues a sound or an effect: each computes values from its
//! inputs (SPEC.md).
//!
//! The hook binds the routine's arguments (layout.rs) to the kernel's call by meaning, checks every range it reads
//! and writes (in the guest window; an output in the game's image declined; inputs over a word the routine stores
//! before it has read them declined), and runs the kernel on copies; on its answer it stores what the routine stores
//! and sets its result, and answers non-zero: the routine returns at once. A call the kernel declines is answered 0,
//! nothing written: the lifted routine runs.
//!
//! - The emitter axes: the routine stores the matrix's plain copy (64 bytes at the object's +0x70) and the kernel's
//!   80 bytes (three unit axes, the position row, the three lengths and a zero word, at +0x270), and returns nothing.
//! - The angle fraction: the routine writes its own frame below the stack pointer (dead at its return) and returns the
//!   fraction in v0 (its low float; the rest of the register zero, as a scalar result leaves it).
//!
//! What a caller can see of either routine is that memory, the result and the callee-saved registers (which it leaves
//! as they were, as the hook does). The scratch registers and the flags it leaves are dead at its return: none of the
//! callers (nine of the emitter axes', six of the angle fraction's, all direct calls) reads one before writing it
//! (docs/dev/reference/native-fx/README.md). FPSR: [`crate::gate_open`].
//!
//! Patched code runs translated (native-hook's README): each hook answers only while [`native_hook::Stock`] says no
//! ExeFS patch of the build writes its routine (layout.rs's `EMITTER_CODE`, `ANGLE_CODE`), asked before any guest read;
//! otherwise the call runs lifted, counted with the reason "patched or unknown code".
//!
//! Check mode: the kernel's answer is kept aside, the regions the routine may write (found from its arguments: the
//! emitter's two blocks of the object; the angle routine writes none a caller can see) copied, the lifted routine run
//! from the hook (its own hook answering 0 meanwhile), and the lifted bytes compared with the copy as the kernel's
//! answer would leave it, then the result, the callee-saved registers, FPCR and FPSR.

use core::cell::Cell;
use core::ffi::c_int;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::check::seen_diff;
use native_hook::mem::{hook_read, host, mark, overlaps};
use native_hook::{Regs, Stock};

use crate::ffi::{self, AngleCall};
use crate::layout::{
    ANGLE_AXIS_X, ANGLE_CODE, ANGLE_FN, ANGLE_FRAME, ANGLE_HI_X, ANGLE_LO_X, ANGLE_MATRIX_X, ANGLE_POSITION_X,
    ANGLE_RESULT_V, ANGLE_SIDE_X, ANGLE_SPREAD_V, ATAN_TABLE_BYTES, ATAN_TABLE_CELL, EMITTER_CODE, EMITTER_COPY,
    EMITTER_EARLY, EMITTER_EARLY_BYTES, EMITTER_FN, EMITTER_MATRIX_X, EMITTER_OBJECT_X, EMITTER_OUT, EMITTER_OUT_BYTES,
    LISTENER_BYTES, MATRIX_BYTES, NEAR_LIMIT_AT, POSITION_BYTES, SP,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// The emitter axes' kernel: the 64 matrix bytes and FZ to the 80 bytes of the answer, or `None` (declined).
pub(crate) type EmitterKernel = fn(&[u8; 64], u32) -> Option<[u8; 80]>;
/// The angle fraction's kernel: its call to the result's float bits, or `None` (declined).
pub(crate) type AngleKernel = fn(&AngleCall) -> Option<u32>;

/// The emitter axes of `kernels/fxt_kernels.c`.
pub(crate) fn emitter_kernel(m: &[u8; 64], fz: u32) -> Option<[u8; 80]> {
    let mut out = [0u8; 80];
    let mut raised = 0u32;
    // SAFETY: `m` is 64 readable bytes, `out` 80 writable ones; the kernel touches nothing else. What it reports it
    // raised is not used (crate::gate_open).
    let done = unsafe { ffi::fxt_emitter_axes(m.as_ptr(), fz as c_int, out.as_mut_ptr(), &raw mut raised) };
    (done != 0).then_some(out)
}

/// The angle fraction of `kernels/fxt_kernels.c`.
pub(crate) fn angle_kernel(call: &AngleCall) -> Option<u32> {
    let (mut answer, mut raised) = (0u32, 0u32);
    // SAFETY: the call's three pointers are host pointers of the ranges the hook resolved (12, 48 and 1,032 bytes);
    // the kernel reads them and writes only `answer` and `raised` (not used: crate::gate_open).
    let done = unsafe { ffi::fxt_angle_fraction(call, &raw mut answer, &raw mut raised) };
    (done != 0).then_some(answer)
}

/// The two kernels the hooks run.
#[derive(Clone, Copy)]
pub(crate) struct Kernels {
    pub emitter: EmitterKernel,
    pub angle: AngleKernel,
}

impl Kernels {
    /// The kernels of `kernels/fxt_kernels.c`.
    pub const REAL: Self = Self { emitter: emitter_kernel, angle: angle_kernel };
}

#[cfg(test)]
thread_local! {
    /// The kernels the hooks run (a test plants a broken one).
    pub(crate) static KERNELS: Cell<Kernels> = const { Cell::new(Kernels::REAL) };
}

fn kernels() -> Kernels {
    #[cfg(test)]
    {
        KERNELS.get()
    }
    #[cfg(not(test))]
    {
        Kernels::REAL
    }
}

thread_local! {
    static EMITTER_INSIDE: Cell<bool> = const { Cell::new(false) };
    static ANGLE_INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// A region a call writes: its guest address, its bytes, what it is (for a mismatch's words).
struct Region {
    at: u64,
    bytes: Vec<u8>,
    what: &'static str,
}

/// The emitter's two stores in guest order, or the angle's scalar result in v0.
enum Answer {
    Emitter(EmitterAnswer),
    Angle(u32),
}

/// `a + d`, or the call declined (a range that wraps is outside the window).
fn at(a: u64, d: u64) -> Result<u64, Reason> {
    a.checked_add(d).ok_or(Reason::Memory)
}

/// The emitter axes' regions it may write, from its arguments: the copy's and the answer's places in the object.
fn emitter_destinations(x: &[u64; 32]) -> Result<[(u64, u64, &'static str); 2], Reason> {
    let obj = x[EMITTER_OBJECT_X];
    Ok([
        (at(obj, EMITTER_COPY)?, MATRIX_BYTES, "the matrix's copy"),
        (at(obj, EMITTER_OUT)?, EMITTER_OUT_BYTES, "the axes and lengths"),
    ])
}

/// The two checked destinations and their bytes, held until the kernel has answered.
struct EmitterAnswer {
    matrix: [u8; 64],
    axes: [u8; 80],
    dest: [(u64, *mut u8); 2],
}

impl EmitterAnswer {
    fn writes(&self) -> [(u64, *mut u8, &[u8]); 2] {
        let [(a, p), (b, q)] = self.dest;
        [(a, p, &self.matrix), (b, q, &self.axes)]
    }

    fn store(&self) {
        for (addr, ptr, bytes) in self.writes() {
            // SAFETY: emitter_answer resolved this whole destination before the kernel ran.
            unsafe { core::ptr::copy_nonoverlapping(bytes.as_ptr(), ptr, bytes.len()) };
            mark(addr, bytes.len() as u64);
        }
    }
}

/// The emitter axes on the registers at the routine's entry: the answer, or why the call runs lifted.
fn emitter_answer(kernel: EmitterKernel, x: &[u64; 32], fpcr: u64) -> Result<EmitterAnswer, Reason> {
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let (obj, mtx) = (x[EMITTER_OBJECT_X], x[EMITTER_MATRIX_X]);
    let mut m = [0u8; 64];
    if !hook_read(mtx, &mut m) {
        return Err(Reason::Memory);
    }
    let dest = emitter_destinations(x)?;
    let mut targets = [(0, core::ptr::null_mut()); 2];
    for (target, &(a, n, _)) in targets.iter_mut().zip(&dest) {
        *target = (a, host(a, n).ok_or(Reason::Memory)?);
        if !crate::writable(a, n) {
            return Err(Reason::Image);
        }
    }
    // (the routine stores one word of the copy before it has read all of the matrix: a matrix over that word is read
    // changed, unless it is the copy's own place, where the word stored is the one read)
    let early = at(obj, EMITTER_EARLY)?;
    if mtx != dest[0].0 && overlaps(mtx, MATRIX_BYTES, early, EMITTER_EARLY_BYTES) {
        return Err(Reason::Overlap);
    }
    // (at the float control the kernel's proof had: native_hook::fp)
    let fz = crate::fz(fpcr);
    let out = native_hook::fp::at_default(|| kernel(&m, fz)).ok_or_else(|| why_declined(&m[..48]))?;
    Ok(EmitterAnswer { matrix: m, axes: out, dest: targets })
}

/// The angle fraction on the registers at the routine's entry: the answer, or why the call runs lifted.
fn angle_answer(kernel: AngleKernel, x: &[u64; 32], v: &[[u64; 2]; 32], fpcr: u64) -> Result<u32, Reason> {
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let (pos, mtx, sp) = (x[ANGLE_POSITION_X], x[ANGLE_MATRIX_X], x[SP]);
    let p = host(pos, POSITION_BYTES).ok_or(Reason::Memory)?;
    let m = host(mtx, LISTENER_BYTES).ok_or(Reason::Memory)?;
    // (the table's cell: the routine reads it only for a point off the axis's origin (SPEC.md 2.3), which only the
    // kernel's sums tell, and the kernel takes the table on every call: read from the image, which cannot fault
    // (crate::image_read). The near limit: the routine reads it only on the spread's path, the spread below 1 and the
    // two axis numbers different (2.4), the one path the kernel uses it on: read there, and +0 on the others, where
    // the kernel does not use it)
    let mut cell = [0; 8];
    if !crate::image_read(ATAN_TABLE_CELL, &mut cell) {
        return Err(Reason::Memory);
    }
    let spread = v[ANGLE_SPREAD_V][0] as u32;
    let (axis, side_axis) = (x[ANGLE_AXIS_X] as u32, x[ANGLE_SIDE_X] as u32);
    let mut near = [0; 4];
    if f32::from_bits(spread) < 1.0 && side_axis != axis && !crate::image_read(NEAR_LIMIT_AT, &mut near) {
        return Err(Reason::Memory);
    }
    let table_at = u64::from_le_bytes(cell);
    let near_limit = u32::from_le_bytes(near);
    let table = host(table_at, ATAN_TABLE_BYTES).ok_or(Reason::Memory)?;
    // (the routine fills its own frame below the stack pointer while it still reads its inputs: the frame must be in
    // the window, and an input there is read changed)
    let frame = sp.checked_sub(ANGLE_FRAME).ok_or(Reason::Memory)?;
    host(frame, ANGLE_FRAME).ok_or(Reason::Memory)?;
    let inputs = [
        (pos, POSITION_BYTES),
        (mtx, LISTENER_BYTES),
        (ATAN_TABLE_CELL, 8),
        (NEAR_LIMIT_AT, 4),
        (table_at, ATAN_TABLE_BYTES),
    ];
    if inputs.iter().any(|&(a, n)| overlaps(a, n, frame, ANGLE_FRAME)) {
        return Err(Reason::Overlap);
    }
    let call = AngleCall {
        position: p,
        matrix: m,
        table,
        near_limit,
        spread,
        lo: x[ANGLE_LO_X] as u32,
        hi: x[ANGLE_HI_X] as u32,
        axis,
        side_axis,
        fz: crate::fz(fpcr) as c_int,
    };
    if call.axis > 2 || call.side_axis > 2 {
        return Err(Reason::Axis);
    }
    // (at the float control the kernel's proof had: native_hook::fp)
    let bits = native_hook::fp::at_default(|| kernel(&call)).ok_or_else(|| {
        // SAFETY: the point's 12 bytes and the frame's 48, resolved above.
        let (p, m) = unsafe { (core::slice::from_raw_parts(p, 12), core::slice::from_raw_parts(m, 48)) };
        let mut floats = [p, m].concat();
        floats.extend_from_slice(&call.spread.to_le_bytes());
        floats.extend_from_slice(&call.near_limit.to_le_bytes());
        why_declined(&floats)
    })?;
    Ok(bits)
}

/// Why a trigger kernel declined, said by its inputs (`floats`: their bytes): a NaN or an infinity among them, or
/// else a value outside the kernel's ordinary domain (SPEC.md sections 1 and 2.6). Asked only of a declined call.
fn why_declined(floats: &[u8]) -> Reason {
    let nonfinite = floats.as_chunks::<4>().0.iter().any(|f| u32::from_le_bytes(*f) & 0x7f80_0000 == 0x7f80_0000);
    if nonfinite { Reason::NonFinite } else { Reason::Declined }
}

/// Check mode's expected bytes: each destination's entry bytes with the answer's stores laid over them in order.
fn expected(dest: &[(u64, u64, &'static str)], a: &EmitterAnswer) -> Option<Vec<Region>> {
    let mut regions = Vec::with_capacity(dest.len());
    for &(d, n, what) in dest {
        let mut b = vec![0u8; n as usize];
        if !host_sys::mem::copy_out(d, &mut b) {
            return None;
        }
        for (at, _, bytes) in a.writes() {
            let (lo, hi) = (d.max(at), (d + n).min(at + bytes.len() as u64));
            if lo < hi {
                let (len, from, to) = ((hi - lo) as usize, (lo - at) as usize, (lo - d) as usize);
                b[to..to + len].copy_from_slice(&bytes[from..from + len]);
            }
        }
        regions.push(Region { at: d, bytes: b, what });
    }
    Some(regions)
}

/// The first destination byte the lifted routine left otherwise, in words.
fn diff(want: &[Region]) -> Option<String> {
    for r in want {
        let mut got = vec![0u8; r.bytes.len()];
        if !host_sys::mem::copy_out(r.at, &mut got) {
            return Some(format!("{}: unreadable after the lifted routine", r.what));
        }
        if let Some(i) = (0..got.len()).find(|&i| r.bytes[i] != got[i]) {
            return Some(format!("{} byte {i}: host {:02x} lifted {:02x}", r.what, r.bytes[i], got[i]));
        }
    }
    None
}

/// A trigger and the state check mode uses to run its lifted routine once.
struct Hook {
    k: Piece,
    at: u64,
    inside: &'static LocalKey<Cell<bool>>,
    /// Whether its routine is the game's own (no ExeFS patch of the build writes it).
    code: &'static Stock,
}

/// The emitter axes' routine, stock or patched (asked once).
pub(crate) static EMITTER_STOCK: Stock = Stock::new(&EMITTER_CODE);
/// The angle fraction's routine, stock or patched (asked once).
pub(crate) static ANGLE_STOCK: Stock = Stock::new(&ANGLE_CODE);

/// A whole function's hook.
fn hook(
    cx: &mut SiteCx<'_, '_>,
    h: &Hook,
    answer: impl FnOnce(&[u64; 32], &[[u64; 2]; 32], u64) -> Result<Answer, Reason>,
) -> i32 {
    let mode = crate::mode_at_call();
    if mode == Mode::Off || (mode == Mode::Check && h.inside.get()) {
        return 0;
    }
    // (patched or unknown code runs translated, in check mode too: nothing to compare)
    if !h.code.is_stock() {
        stats::trigger_done(h.k, Err(Reason::Patched), 0);
        return 0;
    }
    let c = crate::ctx(cx);
    // SAFETY: borrow only register banks owned by the running guest thread. No stores until answer returns.
    let (x, v, fpcr) = unsafe { (&(*c).x, &(*c).vreg, (*c).fpcr) };
    if mode == Mode::Check {
        // SAFETY: the running hook's context. Only check mode compares all the registers.
        let entry = unsafe { Regs::load(c) };
        stats::count(h.k, S::Calls, 1);
        return check(h, c, &entry, answer(x, v, fpcr));
    }
    let done = if ab_off() { Err(Reason::Ab) } else { answer(x, v, fpcr) }.map(|a| match a {
        Answer::Emitter(a) => a.store(),
        // SAFETY: a scalar float result clears the other lanes of the guest thread's register.
        Answer::Angle(bits) => unsafe { (*c).vreg[ANGLE_RESULT_V] = [u64::from(bits), 0] },
    });
    stats::trigger_done(h.k, done, crate::fz(fpcr));
    i32::from(done.is_ok())
}

/// Check mode: the kernel's answer aside, the destinations copied, the lifted routine run from the hook, both
/// compared. A declined call is answered 0 (the lifted routine runs, nothing to compare).
fn check(h: &Hook, c: *mut Ctx, entry: &Regs, answer: Result<Answer, Reason>) -> i32 {
    let a = match answer {
        Ok(a) => a,
        Err(r) => {
            stats::lifted(h.k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(h.k, S::Native, 1);
    stats::count(h.k, S::Fz, i64::from(crate::fz(entry.fpcr)));
    let want = match &a {
        Answer::Emitter(a) => emitter_destinations(&entry.x).ok().and_then(|dest| expected(&dest, a)),
        Answer::Angle(_) => Some(Vec::new()),
    };
    let Some(want) = want.filter(|_| host_sys::call::has(h.at)) else {
        // (no lifted routine to run from here, or a destination unreadable: the routine runs lifted on its own, not
        // compared)
        stats::count(h.k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    };
    h.inside.set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, h.at) };
    h.inside.set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(h.k, S::Checked, 1);
        let mut host_regs = entry.clone();
        let keep = if let Answer::Angle(bits) = a {
            host_regs.v[ANGLE_RESULT_V] = [u64::from(bits), 0];
            1 << ANGLE_RESULT_V
        } else {
            0
        };
        let d = diff(&want).or_else(|| seen_diff(&host_regs, &got, keep)).or_else(|| {
            (got.fpcr != entry.fpcr).then(|| format!("FPCR host {:#x} lifted {:#x}", entry.fpcr, got.fpcr))
        });
        if let Some(what) = d {
            stats::mismatch(h.k, &what);
        }
    } else {
        stats::count(h.k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}

const EMITTER: Hook = Hook { k: Piece::Emitter, at: EMITTER_FN, inside: &EMITTER_INSIDE, code: &EMITTER_STOCK };
const ANGLE: Hook = Hook { k: Piece::Angle, at: ANGLE_FN, inside: &ANGLE_INSIDE, code: &ANGLE_STOCK };

/// `fx.emitterAxes` (entry, can return), first in the emitter axes routine.
pub(crate) fn on_emitter_axes(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, &EMITTER, |x, _, fpcr| emitter_answer(kernels().emitter, x, fpcr).map(Answer::Emitter))
}

/// The angle fraction's hook, for an entry site that can return, first in the routine: slower (65.04 against 49.49 ns
/// a call, the kernel alone against `main` @ `fe0f4577d`'s lift, offline bench), left unwired: no row in `ENGINE`, no
/// site.
#[cfg_attr(not(test), allow(dead_code, reason = "unwired: slower than main's lift; exercised offline"))]
pub(crate) fn on_angle(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, &ANGLE, |x, v, fpcr| angle_answer(kernels().angle, x, v, fpcr).map(Answer::Angle))
}
