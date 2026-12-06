//! The two whole functions, hooked at their entry (`entry` sites that can return): the capsule obstacle's time to
//! impact (`f_820e2520`) and the neighbour's time to collision and penalty (`f_820e1d60`).
//!
//! The kernel reads what the routine reads (through [`crate::range`]) and fills an answer, writing nothing; the hook
//! then stores its bytes in the routine's order (the accumulator, the penalty table, the score table), marks them for
//! the renderer's write watch, sets x0 and answers non-zero: the routine returns at once. A call the kernel declines
//! is answered 0, nothing written: the lifted routine runs.
//!
//! What a caller can see of either routine is the memory it writes, its return value and the callee-saved registers
//! (which it leaves as they were, as the hook does). Its flags and, for the neighbour routine, the upper halves of v8
//! and v9 (cleared by its restore of their lower halves) are dead at its return: its one caller (`f_820e2350` for the
//! capsule, which returns at once to `f_820def60`; `f_820def60` for the neighbour) writes the flags before it reads
//! them, and reads no vector register of the routine's. So neither is handed back.
//!
//! Check mode: the kernel's answer is kept aside, the lifted routine run from the hook (its own hook answering 0
//! meanwhile), and the two compared: every byte the kernel would write, x0, the callee-saved registers and FPSR.

use core::cell::Cell;
use core::ffi::c_int;
use core::mem::MaybeUninit;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::{Part, seen_diff};
use native_hook::mem::{host, mark};

use crate::ffi::{self, Out, Range};
use crate::layout::{AGENT_FN, CAPSULE_FN};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off};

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

/// A done call's answer: x0, and the regions it writes in the routine's store order (guest address, the bytes, what
/// they are, one record's bytes for a mismatch's words).
struct Answer {
    result: u32,
    writes: [Option<(u64, *const u8, usize, &'static str)>; 3],
}

/// The kernel `kernel` on the registers of `c`: the answer, or why the call runs lifted.
fn answer(kernel: Kernel, c: *mut Ctx, o: &mut MaybeUninit<Out>) -> Result<Answer, Reason> {
    // SAFETY: `c` is the running hook's context; plain reads of its fields.
    let (x, stack, fpcr) = unsafe { ((*c).x, (*c).x[31], (*c).fpcr) };
    if fpcr & native_hook::regs::FPCR_NOT_PLAIN != 0 {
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
        let region = |w: c_int, at: u64, bytes: *const u8, n: usize, what| (w != 0).then_some((at, bytes, n, what));
        Ok(Answer {
            result: (*p).result,
            writes: [
                region((*p).acc_w, (*p).acc_at, (&raw const (*p).acc).cast(), 16, "the accumulator"),
                region((*p).pen_w, (*p).pen_at, (&raw const (*p).pen).cast(), 512, "the penalty table, group"),
                region((*p).table_w, (*p).table_at, (&raw const (*p).table).cast(), 512, "the score table, group"),
            ],
        })
    }
}

/// The plain path's stores: every range resolved first (none written when one is outside the window), then each
/// region's bytes in order and its range marked, then x0.
fn store(a: &Answer, c: *mut Ctx) -> Result<(), Reason> {
    let mut to = [core::ptr::null_mut(); 3];
    for (t, w) in to.iter_mut().zip(&a.writes) {
        if let Some((at, _, n, _)) = *w {
            *t = host(at, n as u64).ok_or(Reason::Output)?;
        }
    }
    for (&t, w) in to.iter().zip(&a.writes) {
        if let Some((at, bytes, n, _)) = *w {
            // SAFETY: `t` is the host pointer of the n guest bytes at `at`; `bytes` the kernel's n bytes, in its answer.
            unsafe { core::ptr::copy_nonoverlapping(bytes, t, n) };
            mark(at, n as u64);
        }
    }
    // SAFETY: the running hook's context; the routine's return value, w0 zero-extended as the Arm writes it.
    unsafe { (*c).x[0] = u64::from(a.result) };
    Ok(())
}

/// Check mode's compare after the lifted routine ran: the bytes of each region the kernel would write, x0, then the
/// callee-saved registers and FPSR against the entry's (the routine leaves them as they were).
fn compare(a: &Answer, entry: &Regs, got: &Regs) -> Option<String> {
    if got.x[0] != u64::from(a.result) {
        return Some(format!("x0 host {:#x} lifted {:#x}", a.result, got.x[0]));
    }
    for &(at, bytes, n, what) in a.writes.iter().flatten() {
        let Some(real) = host(at, n as u64) else { return Some(format!("{what}: outside the window")) };
        let unit = if n == 512 { 16 } else { 0 };
        let p = Part { real, buf: bytes.cast_mut(), n, what, unit };
        // SAFETY: both hold n bytes; nothing writes either during the compare.
        if let Some(d) = unsafe { p.diff() } {
            return Some(d);
        }
    }
    seen_diff(entry, got, 0)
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
    let done = answer(kernel, c, &mut o).and_then(|a| store(&a, c));
    match done {
        Ok(()) => stats::count(k, S::Native, 1),
        Err(r) => stats::lifted(k, r),
    }
    stats::call_done();
    i32::from(done.is_ok())
}

/// Check mode: the kernel's answer aside, the lifted routine run from the hook, both compared. A declined call is
/// answered 0 (the lifted routine runs, nothing to compare).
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
    let a = match answer(kernel, c, o) {
        Ok(a) => a,
        Err(r) => {
            stats::lifted(k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(k, S::Native, 1);
    if !host_sys::call::has(at) {
        // (no lifted routine to run from here: the routine runs lifted on its own, not compared)
        stats::count(k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    }
    inside.set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, at) };
    inside.set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(k, S::Checked, 1);
        if let Some(what) = compare(&a, &entry, &got) {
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
