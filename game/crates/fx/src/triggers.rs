//! The two trigger routines, hooked at their entry (`entry` sites that can return): the effect link's emitter axes
//! (`f_8012ba70`) and a sound's angle fraction (`f_806fe5f0`). Neither calls anything, takes a lock, or starts, stops
//! or queues a sound or an effect: each computes values from its inputs (SPEC.md).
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
//! Check mode: the kernel's answer is kept aside, the regions the routine may write (found from its arguments: the
//! emitter's two blocks of the object; the angle routine writes none a caller can see) copied, the lifted routine run
//! from the hook (its own hook answering 0 meanwhile), and the lifted bytes compared with the copy as the kernel's
//! answer would leave it, then the result, the callee-saved registers, FPCR and FPSR.

use core::cell::Cell;
use core::ffi::c_int;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::seen_diff;
use native_hook::mem::{host, mark, overlaps};

use crate::ffi::{self, AngleCall};
use crate::layout::{
    ANGLE_AXIS_X, ANGLE_FN, ANGLE_FRAME, ANGLE_HI_X, ANGLE_LO_X, ANGLE_MATRIX_X, ANGLE_POSITION_X, ANGLE_RESULT_V,
    ANGLE_SIDE_X, ANGLE_SPREAD_V, ATAN_TABLE_BYTES, ATAN_TABLE_CELL, EMITTER_COPY, EMITTER_EARLY, EMITTER_EARLY_BYTES,
    EMITTER_FN, EMITTER_MATRIX_X, EMITTER_OBJECT_X, EMITTER_OUT, EMITTER_OUT_BYTES, LISTENER_BYTES, MATRIX_BYTES,
    NEAR_LIMIT_AT, POSITION_BYTES, SP,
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
#[derive(Clone)]
struct Region {
    at: u64,
    bytes: Vec<u8>,
    what: &'static str,
}

/// A done call's answer: the regions it stores, in the routine's order, and its result in v0 (the angle fraction).
struct Answer {
    writes: Vec<Region>,
    v0: Option<u32>,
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

/// The emitter axes on the registers at the routine's entry: the answer, or why the call runs lifted.
fn emitter_answer(kernel: EmitterKernel, x: &[u64; 32], fpcr: u64) -> Result<Answer, Reason> {
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let (obj, mtx) = (x[EMITTER_OBJECT_X], x[EMITTER_MATRIX_X]);
    let src = host(mtx, MATRIX_BYTES).ok_or(Reason::Memory)?;
    let dest = emitter_destinations(x)?;
    for &(a, n, _) in &dest {
        host(a, n).ok_or(Reason::Memory)?;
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
    let mut m = [0u8; 64];
    // SAFETY: `src` is the host pointer of the 64 matrix bytes, resolved above.
    unsafe { core::ptr::copy_nonoverlapping(src, m.as_mut_ptr(), 64) };
    let out = kernel(&m, crate::fz(fpcr)).ok_or_else(|| why_declined(&m[..48]))?;
    Ok(Answer {
        writes: vec![
            Region { at: dest[0].0, bytes: m.to_vec(), what: dest[0].2 },
            Region { at: dest[1].0, bytes: out.to_vec(), what: dest[1].2 },
        ],
        v0: None,
    })
}

/// The angle fraction on the registers at the routine's entry: the answer, or why the call runs lifted.
fn angle_answer(kernel: AngleKernel, x: &[u64; 32], v: &[[u64; 2]; 32], fpcr: u64) -> Result<Answer, Reason> {
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let (pos, mtx, sp) = (x[ANGLE_POSITION_X], x[ANGLE_MATRIX_X], x[SP]);
    let p = host(pos, POSITION_BYTES).ok_or(Reason::Memory)?;
    let m = host(mtx, LISTENER_BYTES).ok_or(Reason::Memory)?;
    let cell = host(ATAN_TABLE_CELL, 8).ok_or(Reason::Memory)?;
    let near = host(NEAR_LIMIT_AT, 4).ok_or(Reason::Memory)?;
    // SAFETY: the cell's 8 bytes and the limit's 4, resolved above (unaligned reads: guest bytes).
    let (table_at, near_limit) = unsafe { (cell.cast::<u64>().read_unaligned(), near.cast::<u32>().read_unaligned()) };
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
        spread: v[ANGLE_SPREAD_V][0] as u32,
        lo: x[ANGLE_LO_X] as u32,
        hi: x[ANGLE_HI_X] as u32,
        axis: x[ANGLE_AXIS_X] as u32,
        side_axis: x[ANGLE_SIDE_X] as u32,
        fz: crate::fz(fpcr) as c_int,
    };
    if call.axis > 2 || call.side_axis > 2 {
        return Err(Reason::Axis);
    }
    let bits = kernel(&call).ok_or_else(|| {
        // SAFETY: the point's 12 bytes and the frame's 48, resolved above.
        let (p, m) = unsafe { (core::slice::from_raw_parts(p, 12), core::slice::from_raw_parts(m, 48)) };
        let mut floats = [p, m].concat();
        floats.extend_from_slice(&call.spread.to_le_bytes());
        floats.extend_from_slice(&call.near_limit.to_le_bytes());
        why_declined(&floats)
    })?;
    Ok(Answer { writes: Vec::new(), v0: Some(bits) })
}

/// Why a trigger kernel declined, said by its inputs (`floats`: their bytes): a NaN or an infinity among them, or
/// else a value outside the kernel's ordinary domain (SPEC.md sections 1 and 2.6). Asked only of a declined call.
fn why_declined(floats: &[u8]) -> Reason {
    let nonfinite = floats.as_chunks::<4>().0.iter().any(|f| u32::from_le_bytes(*f) & 0x7f80_0000 == 0x7f80_0000);
    if nonfinite { Reason::NonFinite } else { Reason::Declined }
}

/// The plain path's stores: each region's bytes in order and its range marked, then the result.
fn store(a: &Answer, c: *mut Ctx) {
    for r in &a.writes {
        if let Some(t) = host(r.at, r.bytes.len() as u64) {
            // SAFETY: `t` is the host pointer of the region's bytes (resolved and accepted by the answer).
            unsafe { core::ptr::copy_nonoverlapping(r.bytes.as_ptr(), t, r.bytes.len()) };
            mark(r.at, r.bytes.len() as u64);
        }
    }
    if let Some(bits) = a.v0 {
        // SAFETY: the running hook's context; a scalar float result: the low 32 bits, the rest of the register zero.
        unsafe { (*c).vreg[ANGLE_RESULT_V] = [u64::from(bits), 0] };
    }
}

/// Check mode's expected bytes: each destination's entry bytes with the answer's stores laid over them in order.
fn expected(dest: &[(u64, u64, &'static str)], a: &Answer) -> Option<Vec<Region>> {
    let mut regions = Vec::with_capacity(dest.len());
    for &(d, n, what) in dest {
        let mut b = vec![0u8; n as usize];
        if !host_sys::mem::copy_out(d, &mut b) {
            return None;
        }
        for w in &a.writes {
            let (lo, hi) = (d.max(w.at), (d + n).min(w.at + w.bytes.len() as u64));
            if lo < hi {
                let (len, from, to) = ((hi - lo) as usize, (lo - w.at) as usize, (lo - d) as usize);
                b[to..to + len].copy_from_slice(&w.bytes[from..from + len]);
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

/// A piece's hook: the kernel's answer from the registers at entry, the regions the routine may write (check mode).
struct Hook {
    k: Piece,
    at: u64,
    inside: &'static LocalKey<Cell<bool>>,
    answer: fn(&Regs) -> Result<Answer, Reason>,
    destinations: fn(&Regs) -> Vec<(u64, u64, &'static str)>,
}

/// A whole function's hook.
fn hook(cx: &mut SiteCx<'_, '_>, h: &Hook) -> i32 {
    if h.inside.get() {
        return 0;
    }
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    // SAFETY: the running hook's context.
    let entry = unsafe { Regs::load(c) };
    stats::count(h.k, S::Calls, 1);
    if mode == Mode::Check {
        return check(h, c, &entry);
    }
    if ab_off() {
        stats::lifted(h.k, Reason::Ab);
        stats::call_done();
        return 0;
    }
    let done = (h.answer)(&entry).map(|a| store(&a, c));
    match done {
        Ok(()) => {
            stats::count(h.k, S::Native, 1);
            stats::count(h.k, S::Fz, i64::from(crate::fz(entry.fpcr)));
        }
        Err(r) => stats::lifted(h.k, r),
    }
    stats::call_done();
    i32::from(done.is_ok())
}

/// Check mode: the kernel's answer aside, the destinations copied, the lifted routine run from the hook, both
/// compared. A declined call is answered 0 (the lifted routine runs, nothing to compare).
fn check(h: &Hook, c: *mut Ctx, entry: &Regs) -> i32 {
    let a = match (h.answer)(entry) {
        Ok(a) => a,
        Err(r) => {
            stats::lifted(h.k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(h.k, S::Native, 1);
    stats::count(h.k, S::Fz, i64::from(crate::fz(entry.fpcr)));
    let want = expected(&(h.destinations)(entry), &a);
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
        let keep = a.v0.map_or(0, |bits| {
            host_regs.v[ANGLE_RESULT_V] = [u64::from(bits), 0];
            1 << ANGLE_RESULT_V
        });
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

const EMITTER: Hook = Hook {
    k: Piece::Emitter,
    at: EMITTER_FN,
    inside: &EMITTER_INSIDE,
    answer: |r| emitter_answer(kernels().emitter, &r.x, r.fpcr),
    destinations: |r| emitter_destinations(&r.x).map(Vec::from).unwrap_or_default(),
};

const ANGLE: Hook = Hook {
    k: Piece::Angle,
    at: ANGLE_FN,
    inside: &ANGLE_INSIDE,
    answer: |r| angle_answer(kernels().angle, &r.x, &r.v, r.fpcr),
    // (the routine writes only its own frame below the stack pointer, which no caller may read)
    destinations: |_| Vec::new(),
};

/// `fx.emitterAxes` (entry, can return), first in the emitter axes routine.
pub(crate) fn on_emitter_axes(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, &EMITTER)
}

/// `fx.angle` (entry, can return), first in the angle fraction routine.
pub(crate) fn on_angle(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, &ANGLE)
}
