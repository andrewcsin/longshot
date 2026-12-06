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
use crate::layout::{
    BONES_COUNT, BONES_FN, BONES_OUT_X, BONES_POSE_X, IN_RECORD, IN_WEIGHT, OUT_BODY, OUT_HEADER, SKIP_BELOW,
};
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

/// The staged answer and the input weights that select its writes, kept at their original record stride.
pub(crate) struct Staged {
    res: BonesResult,
    scratch: Box<[u8]>,
    inputs: Vec<[u8; IN_RECORD]>,
}

/// Whether the routine skips an input record: its weight's magnitude below the threshold, as an ordered
/// compare (a NaN weight is not skipped; a zero or subnormal one is, flush-to-zero or not). Bones SPEC.md section 2,
/// step 1.
fn skipped(record: &[u8; IN_RECORD]) -> bool {
    u32::from_le_bytes(record[IN_WEIGHT..IN_WEIGHT + 4].try_into().unwrap()) & 0x7fff_ffff < SKIP_BELOW
}

/// The bytes the routine stores in a record it does not skip: the header word, then the scale, the rows and the
/// translation (offset, length); the 12 bytes between are never written.
const STORED: [(usize, usize); 2] = [(0, OUT_HEADER), (OUT_BODY, BONES_RECORD - OUT_BODY)];

thread_local! {
    static STAGED: RefCell<Staged> = RefCell::new(Staged {
        res: BonesResult::default(),
        scratch: vec![0; BONES_RECORD * BONES_MAX].into(),
        inputs: Vec::with_capacity(BONES_MAX),
    });
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_814f9460`.
pub(crate) struct Bones;

impl Whole for Bones {
    const PIECE: Piece = Piece::Bones;
    const FN: u64 = BONES_FN;
    const RET: Ret = Ret::Dead;
    /// (its frame and the library function one of its ways calls, with room)
    const FRAME: u64 = 0x1000;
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
        let n = usize::try_from(s.res.bytes).unwrap_or(usize::MAX).min(s.scratch.len()) / BONES_RECORD;
        s.inputs.resize(n, [0; IN_RECORD]);
        if n != 0 {
            // (the input records the kernel read: in the window, apart from the output, unchanged since)
            let mut addr = [0; 8];
            if !crate::read(call.pose, &mut addr) {
                return Err(Reason::Range);
            }
            let records = u64::from_le_bytes(addr);
            crate::guest(records, (IN_RECORD * n) as u64).ok_or(Reason::Range)?;
            // The full records passed the frame and window checks above. Weights are 80 bytes apart,
            // so every page from the first weight through the last overlaps a weight we must read.
            // Scan the local copy after hook_read releases its protection against guest decommit.
            let end = (n - 1) * IN_RECORD + IN_WEIGHT + 4;
            let weights = &mut s.inputs.as_flattened_mut()[IN_WEIGHT..end];
            if !native_hook::mem::hook_read(records + IN_WEIGHT as u64, weights) {
                return Err(Reason::Range);
            }
        }
        Ok(())
    }
    fn writes(s: &Staged, f: &mut dyn FnMut(u64, &[u8])) {
        for (i, _) in s.inputs.iter().enumerate().filter(|(_, record)| !skipped(record)) {
            let rec = BONES_RECORD * i;
            for (off, len) in STORED {
                f(s.res.at.wrapping_add((rec + off) as u64), &s.scratch[rec + off..rec + off + len]);
            }
        }
    }
    fn outputs(s: &Staged, f: &mut dyn FnMut(u64, u64)) {
        f(s.res.at, (BONES_RECORD * s.inputs.len()) as u64);
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let pose = entry.x[BONES_POSE_X];
        let Some(count) = peek::<2>(pose.wrapping_add(BONES_COUNT)).map(u16::from_le_bytes) else {
            return Vec::new();
        };
        let Some(records) = peek::<8>(pose).map(u64::from_le_bytes) else { return Vec::new() };
        let mut v = Vec::new();
        for i in 0..usize::from(count) {
            let mut rec = [0u8; IN_RECORD];
            if !host_sys::mem::copy_out(records.wrapping_add((IN_RECORD * i) as u64), &mut rec) {
                // (the routine cannot read on: no further destination)
                break;
            }
            if skipped(&rec) {
                continue;
            }
            let at = entry.x[BONES_OUT_X].wrapping_add((BONES_RECORD * i) as u64);
            v.push(Region { at, n: OUT_HEADER, what: "an output record's header word", unit: 0 });
            v.push(Region {
                at: at.wrapping_add(OUT_BODY as u64),
                n: BONES_RECORD - OUT_BODY,
                what: "an output record's scale, rows and translation",
                unit: 0,
            });
        }
        v
    }
}

/// `animation.bones` (entry, can return), first in `f_814f9460`.
pub(crate) fn on_bones(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Bones>(cx)
}
