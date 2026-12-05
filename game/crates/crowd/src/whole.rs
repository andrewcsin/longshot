//! The two whole functions, hooked at their entry (`entry` sites that can return): the capsule obstacle's time to
//! impact (`f_820e2520`) and the neighbour's time to collision and penalty (`f_820e1d60`).
//!
//! The kernel reads what the routine reads (through [`crate::range`]) and fills an answer, writing nothing; the hook
//! then checks every range the answer stores to (in the guest window, and outside the game's main module: a store there
//! is declined), stores the bytes in the routine's order (the accumulator, the penalty table, the score table), marks
//! them for the renderer's write watch, sets x0 and answers non-zero: the routine returns at once. A call the kernel or
//! the range check declines is answered 0, nothing written: the lifted routine runs.
//!
//! What a caller can see of either routine is the memory it writes, its return value and the callee-saved registers
//! (which it leaves as they were, as the hook does). Its flags and, for the neighbour routine, the upper halves of v8
//! and v9 (cleared by its restore of their lower halves) are dead at its return: its one caller (`f_820e2350` for the
//! capsule, which returns at once to `f_820def60`; `f_820def60` for the neighbour) writes the flags before it reads
//! them, and reads no vector register of the routine's. So neither is handed back. FPSR: [`crate::gate_open`].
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
use native_hook::mem::{host, mark, overlaps, span};

use crate::ffi::{self, Out, Range};
use crate::layout::{
    ACC_BYTES, ACC_STACK_ARG, AGENT_FN, CAPSULE_FN, GROUP_BYTES, PENALTIES_BYTES, PENALTIES_CELL_X, SCORES_BYTES,
    SCORES_CELL_X,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{FPSR_IN, Mode, ab_off, gate_open};

/// A whole function's kernel.
pub(crate) type Kernel = unsafe extern "C" fn(*const u64, u64, c_int, Range, *mut Out, *mut c_int) -> c_int;

/// The two kernels the hooks run.
#[derive(Clone, Copy)]
pub(crate) struct Kernels {
    pub capsule: Kernel,
    pub agent: Kernel,
}

impl Kernels {
    /// The kernels of `kernels/crowd_kernels.c`.
    pub const REAL: Self = Self { capsule: ffi::crowd_capsule_820e2520, agent: ffi::crowd_agent_820e1d60 };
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
    let (x, stack, fpcr) = unsafe { ((*c).x, (*c).x[31], (*c).fpcr) };
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let fz = ((fpcr >> 24) & 1) as c_int;
    let mut why: c_int = 0;
    // SAFETY: x holds the eight argument registers the kernel reads; the kernel resolves every guest range it reads
    // through `range` and writes only `o` and `why`.
    if unsafe { kernel(x.as_ptr(), stack, fz, crate::range, o.as_mut_ptr(), &raw mut why) } == 0 {
        return Err(Reason::Kernel(why));
    }
    let p = o.as_ptr();
    // SAFETY: a done call: the kernel set every scalar field, and the bytes of each region it flags written. Each is
    // read through the raw pointer alone, never the whole struct (the regions it did not write are left as they were).
    unsafe {
        // (every flag it reports is one the kernel is taken to start with: nothing goes into FPSR)
        debug_assert_eq!((*p).fpsr_or & !FPSR_IN, 0);
        let region =
            |w: c_int, at: u64, bytes: *const u8, n: usize, what| (w != 0).then_some((Region { at, n, what }, bytes));
        Ok(Answer {
            result: (*p).result,
            writes: [
                region((*p).acc_w, (*p).acc_at, (&raw const (*p).acc).cast(), ACC_BYTES, ACC),
                region((*p).pen_w, (*p).pen_at, (&raw const (*p).pen).cast(), PENALTIES_BYTES, PENALTIES),
                region((*p).table_w, (*p).table_at, (&raw const (*p).table).cast(), SCORES_BYTES, SCORES),
            ],
        })
    }
}

const ACC: &str = "the accumulator";
const PENALTIES: &str = "the penalty table, group";
const SCORES: &str = "the score table, group";

/// The host pointers of the answer's regions, in order, when every one may be stored to: in the guest window and
/// outside the game's main module (its code and read-only data, which the routine never writes). Asked before any
/// store, on the plain path and in check mode alike.
fn destinations_ok(a: &Answer) -> Result<[*mut u8; 3], Reason> {
    let image = host_sys::info::main_image();
    let mut to = [core::ptr::null_mut(); 3];
    for (t, w) in to.iter_mut().zip(&a.writes) {
        if let Some((r, _)) = *w {
            if image.size != 0 && overlaps(r.at, r.n as u64, image.base, image.size) {
                return Err(Reason::Image);
            }
            *t = host(r.at, r.n as u64).ok_or(Reason::Output)?;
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

/// The routine's possible destinations, from its arguments as given at entry (not from the kernel's answer): the
/// score table through its cell, the penalty table through its cell (the neighbour routine), the accumulator through
/// the stack argument. A cell that cannot be read is left out (the routine would not get past it either).
fn destinations(k: Piece, entry: &Regs) -> Vec<Region> {
    let cell = |a: u64| span(a, 8).map(|s| s.ld64(0));
    let mut v = Vec::with_capacity(3);
    if let Some(at) = cell(entry.x[31].wrapping_add(ACC_STACK_ARG)) {
        v.push(Region { at, n: ACC_BYTES, what: ACC });
    }
    if k == Piece::Agent
        && let Some(at) = cell(entry.x[PENALTIES_CELL_X])
    {
        v.push(Region { at, n: PENALTIES_BYTES, what: PENALTIES });
    }
    if let Some(at) = cell(entry.x[SCORES_CELL_X]) {
        v.push(Region { at, n: SCORES_BYTES, what: SCORES });
    }
    v
}

/// Check mode's expected bytes: each destination's entry bytes with the answer's stores laid over them in order.
struct Expected {
    regions: Vec<(Region, Vec<u8>)>,
}

impl Expected {
    /// The destinations (with every region the answer writes, should one fall outside them) copied now, before the
    /// lifted routine runs, then the answer's bytes laid over them. `None`: a destination cannot be read (not
    /// compared).
    fn new(k: Piece, entry: &Regs, a: &Answer) -> Option<Self> {
        let mut all = destinations(k, entry);
        for (r, _) in a.writes.iter().flatten() {
            if !all.iter().any(|d| d.at == r.at && d.n == r.n) {
                all.push(*r);
            }
        }
        let mut regions = Vec::with_capacity(all.len());
        for d in all {
            let mut b = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut b) {
                return None;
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
            regions.push((d, b));
        }
        Some(Self { regions })
    }

    /// The first destination byte the lifted routine left otherwise, in words.
    fn diff(&self) -> Option<String> {
        for (d, want) in &self.regions {
            let mut got = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut got) {
                return Some(format!("{}: unreadable after the lifted routine", d.what));
            }
            if let Some(i) = (0..d.n).find(|&i| want[i] != got[i]) {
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
