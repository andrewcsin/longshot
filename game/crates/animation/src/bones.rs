//! The bones' blended records to their local matrices (`kernels/anim_bones.c`): `f_814f9460`, a whole function hooked
//! at its entry. Its arguments: the pose header (x0), output record 0 (x1, 96 bytes a record). It writes the output
//! records of the header's count and returns nothing; the scratch registers and flags it leaves (x0 and x1 among
//! them) are read by no caller.

use core::cell::{Cell, RefCell};
use core::ffi::c_int;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;

use crate::ffi::{self, BONES_MAX, BONES_RECORD, BonesCall, BonesResult};
use crate::layout::{BONES_COUNT, BONES_FN, BONES_OUT_X, BONES_POSE_X};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Region, Ret, Whole, peek};

/// The bone kernel on its call; 1 done (else `why` says why).
pub(crate) type Kernel = fn(&BonesCall, &mut BonesResult, &mut c_int) -> c_int;

/// `kernels/anim_bones.c`'s.
pub(crate) fn real_kernel(call: &BonesCall, res: &mut BonesResult, why: &mut c_int) -> c_int {
    // SAFETY: the call's resolver checks every guest range the kernel reads; it writes only its scratch (`room`
    // bytes), `res` and `why`.
    unsafe { ffi::anim_bone_matrices(call, res, why) }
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

/// The staged answer: where the records go, and their new bytes (24 KB, a thread's own).
pub(crate) struct Staged {
    res: BonesResult,
    scratch: Box<[u8]>,
}

thread_local! {
    static STAGED: RefCell<Staged> =
        RefCell::new(Staged { res: BonesResult::default(), scratch: vec![0; BONES_RECORD * BONES_MAX].into() });
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_814f9460`.
pub(crate) struct Bones;

impl Whole for Bones {
    const PIECE: Piece = Piece::Bones;
    const FN: u64 = BONES_FN;
    const RET: Ret = Ret::Dead;
    type Staged = Staged;
    fn staged() -> &'static LocalKey<RefCell<Staged>> {
        &STAGED
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx, s: &mut Staged) -> Result<(), Reason> {
        let call = BonesCall {
            pose: c.x[BONES_POSE_X],
            out: c.x[BONES_OUT_X],
            fz: crate::fz(c.fpcr),
            range: crate::range_const,
            store: crate::store_ok,
            scratch: s.scratch.as_mut_ptr(),
            room: s.scratch.len(),
        };
        let mut why: c_int = 0;
        s.res = BonesResult::default();
        if kernel()(&call, &mut s.res, &mut why) == 0 {
            return Err(Reason::Kernel(why));
        }
        Ok(())
    }
    fn writes(s: &Staged, f: &mut dyn FnMut(u64, &[u8])) {
        let n = usize::try_from(s.res.bytes).unwrap_or(usize::MAX).min(s.scratch.len());
        if n != 0 {
            f(s.res.at, &s.scratch[..n]);
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let Some(count) = peek::<2>(entry.x[BONES_POSE_X].wrapping_add(BONES_COUNT)).map(u16::from_le_bytes) else {
            return Vec::new();
        };
        if count == 0 {
            return Vec::new();
        }
        let n = BONES_RECORD * usize::from(count);
        vec![Region { at: entry.x[BONES_OUT_X], n, what: "the output records, record", unit: BONES_RECORD }]
    }
}

/// `animation.bones` (entry, can return), first in `f_814f9460`.
pub(crate) fn on_bones(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Bones>(cx)
}
