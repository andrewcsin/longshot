//! The best candidate's choice loop of `f_820e3140`, hooked at the end of its set-up (a `jump` site to the loop's way
//! out).
//!
//! At the site the set-up has put the loop's state in registers (the tables, the frame, the monitor's cell, the
//! candidates of the first group, the vector constants; none of its groups done). The kernel runs the 32 groups and
//! gives the state the loop leaves at its way out. After the loop `f_820e3140` reads only two registers of it before
//! writing them: v21, the best score of each lane, and v28, the index of the group each came from (it picks the lane
//! of the best score, and calls a leaf with the frame and that index). The loop writes no memory while the Havok
//! monitor is off (the kernel declines when it is on). Every other register the loop leaves is written again before it
//! is read, or is a callee-saved one the routine restores at its return (the leaf preserves them): so the hook hands
//! back v21 and v28 and answers non-zero, and the lifted code goes on at the way out.
//!
//! Check mode: the answer waits ([`PENDING`]), the lifted loop runs, and at the way out (`crowd.chooseEnd`, a `before`
//! site installed only in check mode) v21, v28 and FPSR are compared with it.

use core::cell::RefCell;
use core::ffi::c_int;
use core::mem::MaybeUninit;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::kept_diff;

use crate::ffi::{self, Loop};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off};

/// The registers the hook hands back: the best scores and their indices.
const BEST: usize = 21;
const BEST_INDEX: usize = 28;
const KEPT_V: u32 = 1 << BEST | 1 << BEST_INDEX;

thread_local! {
    /// Check mode: the registers the hook's answer would leave, waiting at the loop's way out for the lifted loop.
    pub(crate) static PENDING: RefCell<Option<Regs>> = const { RefCell::new(None) };
}

/// The kernel on the registers of `c`: v21 and v28 at the loop's way out, or why the loop runs lifted.
fn answer(c: *mut Ctx) -> Result<[[u64; 2]; 2], Reason> {
    // SAFETY: the running hook's context; a plain read.
    let fpcr = unsafe { (*c).fpcr };
    if fpcr & native_hook::regs::FPCR_NOT_PLAIN != 0 {
        return Err(Reason::Gate);
    }
    let fz = ((fpcr >> 24) & 1) as c_int;
    let mut o = MaybeUninit::<Loop>::uninit();
    let mut why: c_int = 0;
    // SAFETY: the kernel reads the context's 32 X and 32 V registers (nothing writes them while it runs), resolves
    // every guest range it reads through `range`, and writes only `o` and `why`.
    let done = unsafe {
        ffi::crowd_choose_820e3140(
            (&raw const (*c).x).cast(),
            (&raw const (*c).vreg).cast(),
            fz,
            crate::range,
            o.as_mut_ptr(),
            &raw mut why,
        )
    };
    if done == 0 {
        return Err(Reason::Kernel(why));
    }
    let p = o.as_ptr();
    // SAFETY: a done call: the kernel wrote both slots (SPEC.md 3.4: BEST and BEST_INDEX are among the loop's
    // outputs); each read alone through the raw pointer.
    unsafe { Ok([(*p).v[BEST], (*p).v[BEST_INDEX]]) }
}

/// `crowd.choose` (a jump to the loop's way out: non-zero, the loop done).
pub(crate) fn on_choose(cx: &mut SiteCx<'_, '_>) -> i32 {
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    stats::count(Piece::Choose, S::Calls, 1);
    if mode == Mode::Check {
        // (an answer left by a loop that did not reach its way out: dropped)
        PENDING.set(None);
        match answer(c) {
            Ok([best, index]) => {
                // SAFETY: the running hook's context.
                let mut want = unsafe { Regs::load(c) };
                want.v[BEST] = best;
                want.v[BEST_INDEX] = index;
                stats::count(Piece::Choose, S::Native, 1);
                PENDING.set(Some(want));
            }
            Err(r) => {
                stats::lifted(Piece::Choose, r);
                stats::call_done();
            }
        }
        // (the lifted loop runs; its way out compares)
        return 0;
    }
    if ab_off() {
        stats::lifted(Piece::Choose, Reason::Ab);
        stats::call_done();
        return 0;
    }
    let done = answer(c);
    match done {
        Ok([best, index]) => {
            // SAFETY: the running hook's context: the two registers handed back.
            unsafe {
                (*c).vreg[BEST] = best;
                (*c).vreg[BEST_INDEX] = index;
            }
            stats::count(Piece::Choose, S::Native, 1);
        }
        Err(r) => stats::lifted(Piece::Choose, r),
    }
    stats::call_done();
    i32::from(done.is_ok())
}

/// `crowd.chooseEnd` (check mode only): the pending answer against the lifted loop's v21, v28 and FPSR.
pub(crate) fn on_choose_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(want) = PENDING.take() else { return 0 };
    let got = Regs::of(cx);
    stats::count(Piece::Choose, S::Checked, 1);
    if let Some(what) = kept_diff(&want, &got, 0, KEPT_V) {
        stats::mismatch(Piece::Choose, &what);
    }
    stats::call_done();
    0
}
