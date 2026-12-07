//! One bone's animation curves at a frame (`kernels/anim_curves.c`): `f_814f0620`, a whole function hooked at its
//! entry. Its arguments: the bone's animation header (x0), its result (x1), its curves' cache records (x2, 32 bytes a
//! curve), the frame (s0). It writes, curve by curve, the curve's cache record (where it changes) and the curve's value
//! into the result at the curve's offset; it returns nothing, and the scratch registers it and the evaluators it calls
//! leave are read by no caller.
//!
//! The kernel reads what the routine reads (the header, the curves, the library's dispatch tables and the key arrays)
//! and checks that nothing the call writes lies on anything it reads; it gives every write as a plan, which the hook
//! stores in the routine's order. The library's dispatch (the four table words, the twelve evaluators the kernel
//! knows) is the supported build's ([`crate::layout::CURVE_LIB`]).

use core::cell::{Cell, RefCell};
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;

use crate::ffi::{self, CACHE_RECORD, CACHE_TOUCHED, CurvesPlan};
use crate::layout::{
    ANIM_X, CACHE_X, CURVE_BYTES, CURVE_LIB, CURVE_OFF, CURVES_FN, CURVES_RESULT_X, FRAME_V, HEADER_COUNT,
    HEADER_CURVES,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Region, Ret, Whole, peek};

/// The curves' kernel: the header, the result, the cache records, the frame, the plan; 1 done.
pub(crate) type Kernel = fn(u64, u64, u64, f32, *mut CurvesPlan) -> core::ffi::c_int;

/// `kernels/anim_curves.c`'s.
pub(crate) fn real_kernel(anim: u64, result: u64, cache: u64, frame: f32, plan: *mut CurvesPlan) -> core::ffi::c_int {
    // SAFETY: the kernel reads guest memory only through the resolver, which checks every range; it writes only the
    // plan, a thread's own.
    unsafe { ffi::anim_bone_curves(crate::range, &raw const CURVE_LIB, anim, result, cache, frame, plan) }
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

/// The staged answer: where the records and the values go, and the kernel's plan (about 10 KB, a thread's own).
pub(crate) struct Staged {
    result: u64,
    cache: u64,
    plan: Box<CurvesPlan>,
}

fn zeroed_plan() -> Box<CurvesPlan> {
    // SAFETY: every field of the plan is an integer or a float array: all zero bytes is a valid plan.
    unsafe { Box::<CurvesPlan>::new_zeroed().assume_init() }
}

thread_local! {
    static STAGED: RefCell<Staged> = RefCell::new(Staged { result: 0, cache: 0, plan: zeroed_plan() });
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_814f0620`.
pub(crate) struct Curves;

impl Whole for Curves {
    const PIECE: Piece = Piece::Curves;
    const FN: u64 = CURVES_FN;
    const RET: Ret = Ret::Dead;
    /// (its frame and the evaluators' it calls, with room)
    const FRAME: u64 = 0x1000;
    fn code() -> Option<&'static native_hook::Stock> {
        Some(&crate::layout::CURVES_CODE)
    }
    type Staged = Staged;
    fn staged() -> &'static LocalKey<RefCell<Staged>> {
        &STAGED
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx, s: &mut Staged) -> Result<(), Reason> {
        let (anim, result, cache) = (c.x[ANIM_X], c.x[CURVES_RESULT_X], c.x[CACHE_X]);
        let frame = f32::from_bits(c.vreg[FRAME_V][0] as u32);
        let plan = &raw mut *s.plan;
        // (at the float control its proof had: native_hook::fp)
        if native_hook::fp::at_default(|| kernel()(anim, result, cache, frame, plan)) == 0 {
            return Err(Reason::Kernel(0));
        }
        (s.result, s.cache) = (result, cache);
        Ok(())
    }
    fn writes(s: &Staged, f: &mut dyn FnMut(u64, &[u8])) {
        let p = &*s.plan;
        for i in 0..(p.n as usize).min(ffi::MAX_CURVES) {
            if p.changed[i] != 0 {
                // (a record's last three bytes are never touched: SPEC.md section 2)
                f(s.cache.wrapping_add((CACHE_RECORD * i) as u64), &p.rec[i][..CACHE_TOUCHED]);
            }
            f(s.result.wrapping_add(u64::from(p.off[i])), &p.val[i].to_le_bytes());
        }
    }
    fn outputs(s: &Staged, f: &mut dyn FnMut(u64, u64)) {
        // (two ranges, not one a write: the records, and the result from its smallest offset to its largest)
        let p = &*s.plan;
        let n = (p.n as usize).min(ffi::MAX_CURVES);
        if n == 0 {
            return;
        }
        f(s.cache, (CACHE_RECORD * n) as u64);
        let (lo, hi) = p.off[..n].iter().fold((u32::MAX, 0), |(lo, hi), &o| (lo.min(o), hi.max(o)));
        f(s.result.wrapping_add(u64::from(lo)), u64::from(hi - lo) + 4);
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let (anim, result, cache) = (entry.x[ANIM_X], entry.x[CURVES_RESULT_X], entry.x[CACHE_X]);
        let Some([n]) = peek::<1>(anim.wrapping_add(HEADER_COUNT)) else { return Vec::new() };
        let n = u64::from(n);
        // each curve's record (but its untouched last bytes), and each value's four bytes, those that meet or touch
        // merged: never the bytes between two values
        let mut v: Vec<Region> = (0..n)
            .map(|i| Region {
                at: cache.wrapping_add(CACHE_RECORD as u64 * i),
                n: CACHE_TOUCHED,
                what: "a curve's cache record",
                unit: 0,
            })
            .collect();
        let curves = peek::<8>(anim.wrapping_add(HEADER_CURVES)).map(u64::from_le_bytes);
        let offs: Option<Vec<u32>> = curves.and_then(|cv| {
            (0..n).map(|i| peek::<4>(cv.wrapping_add(i * CURVE_BYTES + CURVE_OFF)).map(u32::from_le_bytes)).collect()
        });
        let mut offs = offs.unwrap_or_default();
        offs.sort_unstable();
        offs.dedup();
        let mut runs: Vec<(u64, u64)> = Vec::new();
        for o in offs {
            let (lo, hi) = (u64::from(o), u64::from(o) + 4);
            match runs.last_mut() {
                Some(r) if lo <= r.1 => r.1 = r.1.max(hi),
                _ => runs.push((lo, hi)),
            }
        }
        v.extend(runs.into_iter().map(|(lo, hi)| Region {
            at: result.wrapping_add(lo),
            n: (hi - lo) as usize,
            what: "a curve's value",
            unit: 0,
        }));
        v
    }
}

/// `animation.curves` (an entry that could return; unwired: no site), first in `f_814f0620`.
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_curves(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Curves>(cx)
}
