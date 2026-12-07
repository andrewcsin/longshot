//! The best candidate's choice loop of `f_820e3140`, hooked at the end of its set-up (a `jump` site to the loop's way
//! out).
//!
//! At the site the set-up has put the loop's inputs in registers and frame words (the tables, the frame, the monitor's
//! cell, the candidates of the first group, the vector rows; none of its groups done). The hook binds them to the
//! kernel's call by meaning ([`call_of`], layout.rs's registers and frame words), and the kernel runs the 32 groups and
//! gives the best score of each lane and its group's index word. After the loop `f_820e3140` reads only two registers of it before
//! writing them: v21, the best score of each lane, and v28, the index of the group each came from (it picks the lane
//! of the best score, and calls a leaf with the frame and that index). The loop writes no memory while the Havok
//! monitor is off (the kernel declines when it is on). Every other register the loop leaves is written again before it
//! is read, or is a callee-saved one the routine restores at its return (the leaf preserves them): so the hook hands
//! back v21 and v28 and answers non-zero, and the lifted code goes on at the way out.
//!
//! The hook answers only when `f_820e3140` is the game's own, no ExeFS patch of the build writing any of it
//! ([`crate::STOCK`], asked first); otherwise the loop runs lifted, in check mode too.
//!
//! Check mode: the answer waits ([`PENDING`]), the lifted loop runs, and at the way out (`crowd.chooseEnd`, a `before`
//! site installed only in check mode) everything the rest of the routine reads is compared with it: v21 and v28, the
//! integer registers that live through the loop unchanged (x19, x29, SP), and FPSR. An answer whose way out never
//! comes (a second entry first), or that has no way out to wait for (the build places no `crowd.chooseEnd`), is
//! counted as not compared; one still waiting at the close is said as not compared too.

use core::cell::RefCell;
use core::ffi::c_int;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::kept_diff;

use crate::ffi::{self, ChooseCall, ChooseOut};
use crate::layout::{
    AXIS_U_V, AXIS_W_V, BEST_INDEX_V as BEST_INDEX, BEST_V as BEST, BIAS_V, CAND_U_V, CAND_W_V, FRAME_BYTES_BASE,
    FRAME_DESIRE_U, FRAME_DESIRE_W, FRAME_SCALE, FRAME_X, GAIN_V, INDEX_STEP_V, INDEX_V, K_U_V, K_W_V, LANE_MASK_V,
    LIVE_THROUGH_X, MONITOR_CELL_X, OFFSET_V, PEN_X, REACH_V, SHAPE_V, SIDE_U_V, SIDE_W_V, STEP_V, THRESHOLD_V,
    TIMES_X, W_FAR_V, W_NEAR_V, ZERO_V,
};
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// What check mode compares at the way out: the registers the hook hands back, the best scores and their indices, and
/// the integer registers that live through the loop.
const KEPT_V: u32 = 1 << BEST | 1 << BEST_INDEX;
const KEPT_X: u32 = 1 << LIVE_THROUGH_X[0] | 1 << LIVE_THROUGH_X[1] | 1 << LIVE_THROUGH_X[2];

thread_local! {
    /// Check mode: the registers the hook's answer would leave, waiting at the loop's way out for the lifted loop.
    pub(crate) static PENDING: RefCell<Option<Regs>> = const { RefCell::new(None) };
}

/// A vector register's four 32-bit lanes, lane 0 first.
fn lanes(q: [u64; 2]) -> [u32; 4] {
    [q[0] as u32, (q[0] >> 32) as u32, q[1] as u32, (q[1] >> 32) as u32]
}

/// Four 32-bit lanes as a vector register.
fn reg(l: [u32; 4]) -> [u64; 2] {
    [native_hook::regs::lo64(l[0], l[1]), native_hook::regs::lo64(l[2], l[3])]
}

/// A frame word below x29 (`off` bytes), `None` when it is not in the window.
fn frame_word(x29: u64, off: u64) -> Option<u64> {
    native_hook::mem::span(x29.wrapping_sub(off), 8).map(|s| s.ld64(0))
}

/// The kernel's call from the registers at the site (FPCR.FZ `fz`), or why the loop runs lifted.
pub(crate) fn call_of(x: &[u64; 32], v: &[[u64; 2]; 32], fz: c_int) -> Result<ChooseCall, Reason> {
    if v[ZERO_V] != [0, 0] {
        return Err(Reason::Zero);
    }
    let f = x[FRAME_X];
    let words = [FRAME_BYTES_BASE, FRAME_DESIRE_U, FRAME_DESIRE_W, FRAME_SCALE].map(|o| frame_word(f, o));
    let [Some(bytes_base), Some(du), Some(dw), Some(sc)] = words else { return Err(Reason::Frame) };
    let pair = |w: u64| [w as u32, (w >> 32) as u32];
    let row = |r: usize| lanes(v[r]);
    Ok(ChooseCall {
        times: x[TIMES_X],
        pen: x[PEN_X],
        bytes_base,
        monitor_cell: x[MONITOR_CELL_X],
        desire_u: pair(du),
        desire_w: pair(dw),
        scale: pair(sc),
        cand_u: row(CAND_U_V),
        cand_w: row(CAND_W_V),
        offset: row(OFFSET_V),
        step: row(STEP_V),
        threshold: row(THRESHOLD_V),
        reach: row(REACH_V),
        bias: row(BIAS_V),
        shape: row(SHAPE_V),
        gain: row(GAIN_V),
        axis_u: row(AXIS_U_V),
        axis_w: row(AXIS_W_V),
        side_u: row(SIDE_U_V),
        side_w: row(SIDE_W_V),
        k_u: row(K_U_V),
        k_w: row(K_W_V),
        w_far: row(W_FAR_V),
        w_near: row(W_NEAR_V),
        lane_mask: row(LANE_MASK_V),
        best: row(BEST),
        best_index: row(BEST_INDEX),
        index: row(INDEX_V),
        index_step: row(INDEX_STEP_V),
        fz,
        range: crate::range,
    })
}

/// The loop's kernel on its call (a test plants a broken one through [`KERNEL`]).
pub(crate) type Kernel = fn(&ChooseCall, &mut ChooseOut, &mut c_int) -> c_int;

/// `kernels/crowd_kernels.c`'s loop.
pub(crate) fn real_kernel(call: &ChooseCall, o: &mut ChooseOut, why: &mut c_int) -> c_int {
    // SAFETY: the call's resolver checks every guest range the kernel reads; it writes only `o` and `why`.
    unsafe { ffi::crowd_choose(call, o, why) }
}

#[cfg(test)]
thread_local! {
    pub(crate) static KERNEL: core::cell::Cell<Kernel> = const { core::cell::Cell::new(real_kernel) };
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

/// The kernel on the registers of `c`: v21 and v28 at the loop's way out, or why the loop runs lifted.
fn answer(c: *mut Ctx) -> Result<[[u64; 2]; 2], Reason> {
    // SAFETY: the running hook's context; plain reads (nothing writes it while the hook runs).
    let (x, v, fpcr) = unsafe { (&(*c).x, &(*c).vreg, (*c).fpcr) };
    if !gate_open(fpcr) {
        return Err(Reason::Gate);
    }
    let call = call_of(x, v, ((fpcr >> 24) & 1) as c_int)?;
    let mut o = ChooseOut::default();
    let mut why: c_int = 0;
    if kernel()(&call, &mut o, &mut why) == 0 {
        return Err(Reason::Kernel(why));
    }
    Ok([reg(o.best), reg(o.best_index)])
}

/// `crowd.choose` (a jump to the loop's way out: non-zero, the loop done).
pub(crate) fn on_choose(cx: &mut SiteCx<'_, '_>) -> i32 {
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    stats::count(Piece::Choose, S::Calls, 1);
    // (patched code runs translated: the whole routine asked before any guest read; nothing is left pending)
    if !crate::STOCK[Piece::Choose as usize].is_stock() {
        stats::lifted(Piece::Choose, Reason::Patched);
        stats::call_done();
        return 0;
    }
    if mode == Mode::Check {
        if PENDING.take().is_some() {
            // (an answer left by a loop that did not reach its way out: not compared)
            stats::count(Piece::Choose, S::Pending, -1);
            stats::count(Piece::Choose, S::Unchecked, 1);
        }
        match answer(c) {
            Ok([best, index]) => {
                // SAFETY: the running hook's context.
                let mut want = unsafe { Regs::load(c) };
                want.v[BEST] = best;
                want.v[BEST_INDEX] = index;
                stats::count(Piece::Choose, S::Native, 1);
                if crate::END_MISSING.load(core::sync::atomic::Ordering::Relaxed) != 0 {
                    // (no way out placed to compare at)
                    stats::count(Piece::Choose, S::Unchecked, 1);
                    stats::call_done();
                } else {
                    stats::count(Piece::Choose, S::Pending, 1);
                    PENDING.set(Some(want));
                    // (published now: the call is whole, its answer waiting; the way out counts its compare)
                    stats::commit();
                }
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

/// `crowd.chooseEnd` (check mode only): the pending answer against the lifted loop's v21, v28, x19, x29, SP and FPSR.
pub(crate) fn on_choose_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(want) = PENDING.take() else { return 0 };
    let got = Regs::of(cx);
    stats::count(Piece::Choose, S::Pending, -1);
    stats::count(Piece::Choose, S::Checked, 1);
    let fpcr = || (want.fpcr != got.fpcr).then(|| format!("FPCR host {:#x} lifted {:#x}", want.fpcr, got.fpcr));
    if let Some(what) = kept_diff(&want, &got, KEPT_X, KEPT_V).or_else(fpcr) {
        stats::mismatch(Piece::Choose, &what);
    }
    stats::call_done();
    0
}
