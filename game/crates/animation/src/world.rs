//! The bones' world matrices from their parents (`kernels/anim_world.c`): `f_81501180`, a whole function hooked at its
//! entry. Its arguments: the pose (x0), the first bone and one past the last (w1, w2, signed). It writes the world
//! matrices of those bones (64 bytes each, in the pose's world matrices) and returns nothing; it is a leaf with no
//! frame, never writes x0, and the scratch registers and flags it leaves are read by no caller (it is reached only by
//! a tail branch, and its callers' callers write them first).

use core::cell::{Cell, RefCell};
use core::ffi::c_int;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;

use crate::ffi::{self, WORLD_MATRIX, WorldCall, WorldOut};
use crate::layout::{END_X, FIRST_X, POSE_WORLD, POSE_X, WORLD_FN};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Region, Ret, Whole, peek};

/// The world kernel on its call; 1 done (else `why` says why).
pub(crate) type Kernel = fn(&WorldCall, *mut WorldOut, &mut c_int) -> c_int;

/// `kernels/anim_world.c`'s.
pub(crate) fn real_kernel(call: &WorldCall, o: *mut WorldOut, why: &mut c_int) -> c_int {
    // SAFETY: the call's resolvers check every guest range the kernel touches; it writes only `o` and `why`.
    unsafe { ffi::anim_world(call, o, why) }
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

fn zeroed_out() -> Box<WorldOut> {
    // SAFETY: integers and a byte array: all zero bytes is a valid answer.
    unsafe { Box::<WorldOut>::new_zeroed().assume_init() }
}

thread_local! {
    /// The kernel's answer (16 KB, a thread's own).
    static STAGED: RefCell<Box<WorldOut>> = RefCell::new(zeroed_out());
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_81501180`.
pub(crate) struct World;

impl Whole for World {
    const PIECE: Piece = Piece::World;
    const FN: u64 = WORLD_FN;
    const RET: Ret = Ret::Kept;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    fn code() -> Option<&'static native_hook::Stock> {
        Some(&crate::layout::WORLD_CODE)
    }
    type Staged = Box<WorldOut>;
    fn staged() -> &'static LocalKey<RefCell<Box<WorldOut>>> {
        &STAGED
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx, s: &mut Box<WorldOut>) -> Result<(), Reason> {
        let call = WorldCall {
            pose: c.x[POSE_X],
            first: c.x[FIRST_X] as u32 as i32,
            end: c.x[END_X] as u32 as i32,
            fz: crate::fz(c.fpcr),
            range: crate::range,
            store: crate::store,
        };
        let mut why: c_int = 0;
        let o = &raw mut **s;
        // (at the float control its proof had: native_hook::fp)
        if native_hook::fp::at_default(|| kernel()(&call, o, &mut why)) == 0 {
            return Err(Reason::Kernel(why));
        }
        Ok(())
    }
    fn writes(s: &Box<WorldOut>, f: &mut dyn FnMut(u64, &[u8])) {
        if s.written != 0 {
            f(s.at, &s.data[..(s.bytes as usize).min(s.data.len())]);
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let (first, end) = (i64::from(entry.x[FIRST_X] as u32 as i32), i64::from(entry.x[END_X] as u32 as i32));
        if first >= end {
            return Vec::new();
        }
        let Some(world) = peek::<8>(entry.x[POSE_X].wrapping_add(POSE_WORLD)).map(u64::from_le_bytes) else {
            return Vec::new();
        };
        let m = WORLD_MATRIX as i64;
        let n = ((end - first) * m) as usize;
        if n > ffi::WORLD_MAX * WORLD_MATRIX {
            // (more than the kernel answers: declined before this is asked)
            return Vec::new();
        }
        let at = world.wrapping_add((first * m) as u64);
        vec![Region { at, n, what: "the world matrices, bone", unit: WORLD_MATRIX }]
    }
}

/// `animation.world` (an entry that could return; unwired: no site), first in `f_81501180`.
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_world(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<World>(cx)
}
