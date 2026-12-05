//! The two whole functions, hooked at their entry (`entry` sites that can return): the capsule obstacle's time to
//! impact (`f_820e2520`) and the neighbour's time to collision and penalty (`f_820e1d60`).
//!
//! The hook binds the routine's arguments (layout.rs: the argument registers, the stack pointer) to the kernel's call
//! by meaning. The kernel reads what the routine reads (through [`crate::range`]), accepts every region it would write
//! through [`crate::store`] (in the guest window, and outside the game's main module) or declines, and fills an answer,
//! writing nothing; the hook stores the bytes in the routine's order (the accumulator, the penalty table, the score
//! table), marks them for the renderer's write watch, sets x0 and answers non-zero: the routine returns at once. A
//! call the kernel declines is answered 0, nothing written: the lifted routine runs.
//!
//! What a caller can see of either routine is the memory it writes, its return value and the callee-saved registers
//! (which it leaves as they were, as the hook does). Everything else it leaves (its scratch registers, the flags) is
//! dead at its return: its one caller (`f_820e2350` for the capsule, which returns at once to `f_820def60`;
//! `f_820def60` for the neighbour) writes them before it reads them. FPSR: [`crate::gate_open`].
//!
//! Check mode: the kernel's answer is kept aside, the routine's possible destinations (from its arguments: the score
//! table through its cell, the penalty table through its cell, the accumulator through the stack argument) copied, the
//! lifted routine run from the hook (its own hook answering 0 meanwhile), and the lifted bytes of every destination
//! compared with the copy as the kernel's answer would leave it, then x0, the callee-saved registers and FPSR. A
//! destination the kernel says it does not write must come out of the lifted routine unchanged.

use core::cell::Cell;
use core::ffi::c_int;
use core::mem::MaybeUninit;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::seen_diff;
use native_hook::mem::mark;

use crate::ffi::{self, AgentCall, CapsuleCall, Out};
use crate::layout::{
    ACC_BYTES, ACC_STACK_ARG, AGENT_FN, AGENT_FRAME, AGENT_X, BLOCK_TIME, CAPSULE_FN, CAPSULE_FRAME, CAPSULE_X,
    CHAR_WEIGHT, GROUP_BYTES, PENALTIES_BYTES, PENALTIES_CELL_X, SCORES_BYTES, SCORES_CELL_X, SP,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// A whole function's kernel: its routine's registers at entry and FPCR.FZ to its answer (1 done, 0 declined).
pub(crate) type Kernel = fn(&[u64; 32], c_int, *mut Out, &mut c_int) -> c_int;

/// The capsule routine's kernel on the registers at its entry.
pub(crate) fn capsule_kernel(x: &[u64; 32], fz: c_int, o: *mut Out, why: &mut c_int) -> c_int {
    let [position, end1, end2, radius, push, block, table_cell] = CAPSULE_X.map(|r| x[r]);
    let call = CapsuleCall {
        position,
        end1,
        end2,
        radius,
        push,
        block,
        table_cell,
        stack: x[SP],
        fz,
        range: crate::range,
        store: crate::store,
    };
    // SAFETY: the call's resolvers check every guest range the kernel touches; it writes only `o` and `why`.
    unsafe { ffi::crowd_capsule(&raw const call, o, why) }
}

/// The neighbour routine's kernel on the registers at its entry.
pub(crate) fn agent_kernel(x: &[u64; 32], fz: c_int, o: *mut Out, why: &mut c_int) -> c_int {
    let [this, other, normal, block, pair, push, table_cell, pen_cell] = AGENT_X.map(|r| x[r]);
    let call = AgentCall {
        this,
        other,
        normal,
        block,
        pair,
        push,
        table_cell,
        pen_cell,
        stack: x[SP],
        fz,
        range: crate::range,
        store: crate::store,
    };
    // SAFETY: as capsule_kernel's.
    unsafe { ffi::crowd_agent(&raw const call, o, why) }
}

/// The two kernels the hooks run.
#[derive(Clone, Copy)]
pub(crate) struct Kernels {
    pub capsule: Kernel,
    pub agent: Kernel,
}

impl Kernels {
    /// The kernels of `kernels/crowd_kernels.c`.
    pub const REAL: Self = Self { capsule: capsule_kernel, agent: agent_kernel };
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
    static CAPSULE_INSIDE: Cell<bool> = const { Cell::new(false) };
    static AGENT_INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// A region a call may write: its guest address, its bytes, what it is (for a mismatch's words).
#[derive(Clone, Copy)]
struct Region {
    at: u64,
    n: usize,
    what: &'static str,
}

/// A done call's answer: x0, and the regions it writes in the routine's store order (each with the kernel's bytes).
struct Answer {
    result: u32,
    writes: [Option<(Region, *const u8)>; 3],
}

/// The kernel `kernel` on the registers of `c`: the answer, or why the call runs lifted.
fn answer(kernel: Kernel, c: *mut Ctx, o: &mut MaybeUninit<Out>) -> Result<Answer, Reason> {
    // SAFETY: `c` is the running hook's context; plain reads of its fields.
    let (x, fpcr) = unsafe { ((*c).x, (*c).fpcr) };
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let fz = ((fpcr >> 24) & 1) as c_int;
    let mut why: c_int = 0;
    if kernel(&x, fz, o.as_mut_ptr(), &mut why) == 0 {
        return Err(Reason::Kernel(why));
    }
    let p = o.as_ptr();
    // SAFETY: a done call: the kernel set the result and the three flags, and the address and bytes of each region
    // it flags written, nothing else (kernels/crowd_kernels.h). So the flags are read first, and a region's address
    // only when its flag is set ([`written`]); each field through the raw pointer alone, never the whole struct.
    unsafe {
        let flags = [(*p).acc_written, (*p).pen_written, (*p).table_written];
        let mut writes = [None; 3];
        for (i, w) in writes.iter_mut().enumerate() {
            if flags[i] != 0 {
                *w = Some(written(p, i));
            }
        }
        Ok(Answer { result: (*p).result, writes })
    }
}

/// Region `i` of a done answer, in the routine's store order (0 the accumulator, 1 the penalty table, 2 the score
/// table): its address and its bytes. The only read of a region's address.
///
/// # Safety
/// `p` is a done answer that flags region `i` written (the kernel set its address and bytes).
unsafe fn written(p: *const Out, i: usize) -> (Region, *const u8) {
    #[cfg(test)]
    ADDRESSES_READ.with(|r| r.set(r.get() | 1 << i));
    // SAFETY: as the caller promises; each field through the raw pointer.
    unsafe {
        match i {
            0 => (Region { at: (*p).acc_at, n: ACC_BYTES, what: ACC }, (&raw const (*p).acc).cast::<u8>()),
            1 => (Region { at: (*p).pen_at, n: PENALTIES_BYTES, what: PENALTIES }, (&raw const (*p).pen).cast::<u8>()),
            _ => (Region { at: (*p).table_at, n: SCORES_BYTES, what: SCORES }, (&raw const (*p).table).cast::<u8>()),
        }
    }
}

#[cfg(test)]
thread_local! {
    /// (tests) The regions whose address [`written`] read on this thread: bit `i` for region `i`.
    pub(crate) static ADDRESSES_READ: Cell<u8> = const { Cell::new(0) };
}

const ACC: &str = "the accumulator";
const PENALTIES: &str = "the penalty table, group";
const SCORES: &str = "the score table, group";

/// The host pointers of the answer's regions, in order (the kernel had each accepted by [`crate::store`]: a region
/// it did not is a decline, never seen).
fn destinations_ok(a: &Answer) -> Result<[*mut u8; 3], Reason> {
    let mut to = [core::ptr::null_mut(); 3];
    for (t, w) in to.iter_mut().zip(&a.writes) {
        if let Some((r, _)) = *w {
            *t = (crate::store(r.at, r.n as u64)).cast::<u8>();
            if t.is_null() {
                return Err(Reason::Output);
            }
        }
    }
    Ok(to)
}

/// The plain path's stores: each region's bytes in order and its range marked, then x0.
fn store(a: &Answer, to: [*mut u8; 3], c: *mut Ctx) {
    for (&t, w) in to.iter().zip(&a.writes) {
        if let Some((r, bytes)) = *w {
            // SAFETY: `t` is the host pointer of the r.n guest bytes at r.at; `bytes` the kernel's, in its answer.
            unsafe { core::ptr::copy_nonoverlapping(bytes, t, r.n) };
            mark(r.at, r.n as u64);
        }
    }
    // SAFETY: the running hook's context; the routine's return value, w0 zero-extended as the Arm writes it.
    unsafe { (*c).x[0] = u64::from(a.result) };
}

/// What the routine writes on the call's path, from its arguments at entry and the return value (which check mode
/// compares with the lifted routine's before anything else), never from the kernel's flags: the score table on every
/// way out that does arithmetic; the capsule's accumulator and the neighbour's when the routine returns 1 (inside the
/// capsule, the characters overlapping); the neighbour's penalty table when it returns 0 (apart). The ways out that
/// write nothing come first, told by the first value each routine reads: the capsule's first time zero, the
/// neighbour's weight zero. A cell that cannot be read is left out (the routine would not get past it either). The
/// ways out that return 0 having written nothing (behind the capsule, a zero share) are among these: the routine
/// leaves the table as it was there, which is what is compared.
fn destinations(k: Piece, entry: &Regs, result: u32) -> Vec<Region> {
    // (every probe a copy that never faults: a cell the path does not read may be on a page with nothing behind it)
    let word = |a: u64| {
        let mut b = [0u8; 8];
        host_sys::mem::copy_out(a, &mut b).then(|| u64::from_le_bytes(b))
    };
    let float_zero = |a: u64| {
        let mut b = [0u8; 4];
        host_sys::mem::copy_out(a, &mut b) && u32::from_le_bytes(b) & 0x7fff_ffff == 0
    };
    let nothing = match k {
        Piece::Capsule => float_zero(entry.x[CAPSULE_X[5]].wrapping_add(BLOCK_TIME)),
        _ => float_zero(entry.x[AGENT_X[1]].wrapping_add(CHAR_WEIGHT)),
    };
    if nothing {
        return Vec::new();
    }
    let mut v = Vec::with_capacity(2);
    if result == 1
        && let Some(at) = word(entry.x[SP].wrapping_add(ACC_STACK_ARG))
    {
        v.push(Region { at, n: ACC_BYTES, what: ACC });
    }
    if k == Piece::Agent
        && result == 0
        && let Some(at) = word(entry.x[PENALTIES_CELL_X])
    {
        v.push(Region { at, n: PENALTIES_BYTES, what: PENALTIES });
    }
    if let Some(at) = word(entry.x[SCORES_CELL_X]) {
        v.push(Region { at, n: SCORES_BYTES, what: SCORES });
    }
    v
}

/// The routine's own stack frame, `[SP - frame, SP)` at entry: what it leaves there is dead at its return (the
/// kernels' interface), so check mode never compares those bytes of a region the answer does not write. (A region it
/// writes never meets the frame: the kernel reads every region it stores first, and declines a read in its frame.)
fn frame(k: Piece, entry: &Regs) -> (u64, u64) {
    let n = if k == Piece::Capsule { CAPSULE_FRAME } else { AGENT_FRAME };
    let sp = entry.x[SP];
    (sp.wrapping_sub(n), sp)
}

/// Check mode's expected bytes: each destination's entry bytes with the answer's stores laid over them in order.
struct Expected {
    /// Each region, its expected bytes, and the guest bytes of it not compared (the routine's dead frame, for a
    /// region the answer does not write).
    regions: Vec<(Region, Vec<u8>, (u64, u64))>,
}

impl Expected {
    /// The path's destinations (with every region the answer writes, should one fall outside them) copied now, before
    /// the lifted routine runs, then the answer's bytes laid over them. A destination of the inputs that cannot be read
    /// is left out (the routine cannot write it either); `None` (not compared) only when a region the answer writes
    /// cannot be read.
    fn new(k: Piece, entry: &Regs, a: &Answer) -> Option<Self> {
        let dead = frame(k, entry);
        let mut all: Vec<(Region, bool)> = destinations(k, entry, a.result).into_iter().map(|d| (d, false)).collect();
        for (r, _) in a.writes.iter().flatten() {
            match all.iter_mut().find(|(d, _)| d.at == r.at && d.n == r.n) {
                Some(d) => d.1 = true,
                None => all.push((*r, true)),
            }
        }
        let mut regions = Vec::with_capacity(all.len());
        for (d, written) in all {
            let mut b = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut b) {
                if written {
                    return None;
                }
                continue;
            }
            for (w, bytes) in a.writes.iter().flatten() {
                let (lo, hi) = (d.at.max(w.at), (d.at + d.n as u64).min(w.at + w.n as u64));
                if lo < hi {
                    let (n, from, to) = ((hi - lo) as usize, (lo - w.at) as usize, (lo - d.at) as usize);
                    // SAFETY: the kernel's region holds w.n bytes, and [from, from + n) is inside it.
                    let src = unsafe { core::slice::from_raw_parts(bytes.add(from), n) };
                    b[to..to + n].copy_from_slice(src);
                }
            }
            regions.push((d, b, if written { (0, 0) } else { dead }));
        }
        Some(Self { regions })
    }

    /// The first destination byte the lifted routine left otherwise, in words.
    fn diff(&self) -> Option<String> {
        for (d, want, (lo, hi)) in &self.regions {
            let mut got = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut got) {
                return Some(format!("{}: unreadable after the lifted routine", d.what));
            }
            let dead = |i: usize| (*lo..*hi).contains(&d.at.wrapping_add(i as u64));
            if let Some(i) = (0..d.n).find(|&i| want[i] != got[i] && !dead(i)) {
                return Some(if d.n == ACC_BYTES {
                    format!("{} byte {i}: host {:02x} lifted {:02x}", d.what, want[i], got[i])
                } else {
                    format!(
                        "{} {} byte {}: host {:02x} lifted {:02x}",
                        d.what,
                        i / GROUP_BYTES,
                        i % GROUP_BYTES,
                        want[i],
                        got[i]
                    )
                });
            }
        }
        None
    }
}

/// A whole function's hook: piece `k`, its routine at `at`, its kernel.
fn hook(cx: &mut SiteCx<'_, '_>, k: Piece, at: u64, inside: &'static LocalKey<Cell<bool>>, kernel: Kernel) -> i32 {
    if inside.get() {
        return 0;
    }
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    stats::count(k, S::Calls, 1);
    let mut o = MaybeUninit::<Out>::uninit();
    if mode == Mode::Check {
        return check(k, at, inside, kernel, c, &mut o);
    }
    if ab_off() {
        stats::lifted(k, Reason::Ab);
        stats::call_done();
        return 0;
    }
    let done = answer(kernel, c, &mut o).and_then(|a| destinations_ok(&a).map(|to| store(&a, to, c)));
    match done {
        Ok(()) => stats::count(k, S::Native, 1),
        Err(r) => stats::lifted(k, r),
    }
    stats::call_done();
    i32::from(done.is_ok())
}

/// Check mode: the kernel's answer aside, the destinations copied, the lifted routine run from the hook, both
/// compared. A declined call is answered 0 (the lifted routine runs, nothing to compare).
fn check(
    k: Piece,
    at: u64,
    inside: &'static LocalKey<Cell<bool>>,
    kernel: Kernel,
    c: *mut Ctx,
    o: &mut MaybeUninit<Out>,
) -> i32 {
    // SAFETY: the running hook's context.
    let entry = unsafe { Regs::load(c) };
    let a = match answer(kernel, c, o).and_then(|a| destinations_ok(&a).map(|_| a)) {
        Ok(a) => a,
        Err(r) => {
            stats::lifted(k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(k, S::Native, 1);
    let expected = Expected::new(k, &entry, &a);
    let Some(expected) = expected.filter(|_| host_sys::call::has(at)) else {
        // (no lifted routine to run from here, or a destination unreadable: the routine runs lifted on its own, not
        // compared)
        stats::count(k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    };
    inside.set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, at) };
    inside.set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(k, S::Checked, 1);
        let d = if got.x[0] == u64::from(a.result) {
            expected.diff().or_else(|| seen_diff(&entry, &got, 0))
        } else {
            Some(format!("x0 host {:#x} lifted {:#x}", a.result, got.x[0]))
        };
        if let Some(what) = d {
            stats::mismatch(k, &what);
        }
    } else {
        stats::count(k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}

/// `crowd.capsule` (entry, can return), first in the capsule routine.
pub(crate) fn on_capsule(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, Piece::Capsule, CAPSULE_FN, &CAPSULE_INSIDE, kernels().capsule)
}

/// `crowd.agent` (entry, can return), first in the neighbour routine.
pub(crate) fn on_agent(cx: &mut SiteCx<'_, '_>) -> i32 {
    hook(cx, Piece::Agent, AGENT_FN, &AGENT_INSIDE, kernels().agent)
}
