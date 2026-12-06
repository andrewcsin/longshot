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
use native_hook::mem::overlaps;

use crate::ffi::{self, BONES_MAX, BONES_RECORD, BonesCall, BonesResult};
use crate::layout::{
    BONES_COUNT, BONES_FN, BONES_HEADER, BONES_OUT_X, BONES_POSE_X, IN_RECORD, IN_WEIGHT, OUT_BODY, OUT_HEADER,
    OUT_ROWS, OUT_TRANSLATION, SKIP_BELOW,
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

/// The staged answer and the bytes the kernel read, kept at their original record strides: the input records and the
/// output records' old bytes.
pub(crate) struct Staged {
    res: BonesResult,
    scratch: Box<[u8]>,
    /// The output records' old bytes as the kernel takes them: each header word of a record not skipped, read where the
    /// routine reads it, and [`NOT_COMPUTED`] in its first row's last lane. The rest is never read from the guest and
    /// never stored.
    old: Box<[u8]>,
    inputs: Vec<[u8; IN_RECORD]>,
}

/// Whether the routine skips an input record: its weight's magnitude below the threshold, as an ordered
/// compare (a NaN weight is not skipped; a zero or subnormal one is, flush-to-zero or not). Bones SPEC.md section 2,
/// step 1.
fn skipped(record: &[u8; IN_RECORD]) -> bool {
    u32::from_le_bytes(record[IN_WEIGHT..IN_WEIGHT + 4].try_into().unwrap()) & 0x7fff_ffff < SKIP_BELOW
}

/// Where a record's rows are told apart: the first row's last lane, which every computed record stores as `+0`.
const ROW0_LANE3: usize = OUT_ROWS + 12;
/// What the hook puts there before the kernel runs: still there after it, the record kept its old rows.
const NOT_COMPUTED: [u8; 4] = [0xff; 4];

/// The pose header's address and the two ranges served from the hook's copies (guest address, bytes, host copy).
type Served = (u64, [(u64, u64, *const u8); 2]);

thread_local! {
    static STAGED: RefCell<Staged> = RefCell::new(Staged {
        res: BonesResult::default(),
        scratch: vec![0; BONES_RECORD * BONES_MAX].into(),
        old: vec![0; BONES_RECORD * BONES_MAX].into(),
        inputs: Vec::with_capacity(BONES_MAX),
    });
    static INSIDE: Cell<bool> = const { Cell::new(false) };
    /// While the kernel runs: the pose header (read in place) and the two ranges it reads from the hook's copies
    /// (guest address, bytes, host copy; none when the hook took none).
    static SERVED: Cell<Served> = const { Cell::new((0, [(0, 0, core::ptr::null()); 2])) };
}

/// The bone kernel's read resolver: the hook's copies of the input records and of the output records' old bytes, the
/// pose header in place ([`crate::range_const`]); null for anything else (the kernel declines).
extern "C" fn served(a: u64, n: u64) -> *const core::ffi::c_void {
    let (pose, copies) = SERVED.get();
    if let Some(&(_, _, p)) = copies.iter().find(|&&(at, len, p)| at == a && len == n && !p.is_null()) {
        return p.cast();
    }
    if a == pose && n <= BONES_HEADER { crate::range_const(a, n) } else { core::ptr::null() }
}

/// The bytes the kernel reads, read as the routine reads them, into `s.inputs` (the records) and `s.old`: the header's
/// count and records' address; the weights, from the first through the last in one read (at an 80-byte stride every
/// page of that span holds a weight the routine reads; the bytes between are the records' own); record 0's bytes
/// before its weight when it is not skipped; and each header word of a record not skipped. The records' address, or
/// `None` with nothing taken: the kernel then reads no records and declines by its own reason (no records it may
/// read, too many, an output over the header or the records).
fn take(pose: u64, out: u64, s: &mut Staged) -> Option<u64> {
    let (mut count, mut addr) = ([0; 2], [0; 8]);
    if !crate::read(pose, &mut addr) || !crate::read(pose.wrapping_add(BONES_COUNT), &mut count) {
        return None;
    }
    let (n, records) = (usize::from(u16::from_le_bytes(count)), u64::from_le_bytes(addr));
    if n == 0 {
        return Some(records);
    }
    if n > BONES_MAX {
        return None;
    }
    let (in_bytes, out_bytes) = ((IN_RECORD * n) as u64, (BONES_RECORD * n) as u64);
    if overlaps(out, out_bytes, pose, BONES_HEADER) || overlaps(out, out_bytes, records, in_bytes) {
        return None;
    }
    crate::guest(records, in_bytes)?;
    crate::guest(out, out_bytes)?;
    s.inputs.resize(n, [0; IN_RECORD]);
    let end = (n - 1) * IN_RECORD + IN_WEIGHT + 4;
    if !crate::read(records.wrapping_add(IN_WEIGHT as u64), &mut s.inputs.as_flattened_mut()[IN_WEIGHT..end]) {
        return None;
    }
    if !skipped(&s.inputs[0]) && !crate::read(records, &mut s.inputs[0][..IN_WEIGHT]) {
        return None;
    }
    for (i, _) in s.inputs.iter().enumerate().filter(|(_, record)| !skipped(record)) {
        let rec = BONES_RECORD * i;
        if !crate::read(out.wrapping_add(rec as u64), &mut s.old[rec..rec + OUT_HEADER]) {
            return None;
        }
        s.old[rec + ROW0_LANE3..rec + ROW0_LANE3 + 4].copy_from_slice(&NOT_COMPUTED);
    }
    Some(records)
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
        let (pose, out) = (c.x[BONES_POSE_X], c.x[BONES_OUT_X]);
        s.inputs.clear();
        let mut copies = [(0, 0, core::ptr::null()); 2];
        match take(pose, out, s) {
            Some(records) if !s.inputs.is_empty() => {
                let n = s.inputs.len();
                copies = [
                    (records, (IN_RECORD * n) as u64, s.inputs.as_flattened().as_ptr()),
                    (out, (BONES_RECORD * n) as u64, s.old.as_ptr()),
                ];
            }
            Some(_) => {}
            None => s.inputs.clear(),
        }
        let call = BonesCall {
            pose,
            out,
            fz: crate::fz(c.fpcr),
            range: served,
            store: crate::store_ok,
            scratch: s.scratch.as_mut_ptr(),
            room: s.scratch.len(),
        };
        let mut why: c_int = 0;
        s.res = BonesResult::default();
        SERVED.set((pose, copies));
        let done = kernel()(&call, &mut s.res, &mut why);
        SERVED.set((0, [(0, 0, core::ptr::null()); 2]));
        if done == 0 {
            return Err(Reason::Kernel(why));
        }
        // (the kernel read the hook's copies, of the count the hook read; a count changed under the call: lifted)
        if s.res.bytes != (BONES_RECORD * s.inputs.len()) as u64 {
            return Err(Reason::Range);
        }
        Ok(())
    }
    /// For each record not skipped (by the weights the kernel read): its header word, its scale, its translation, and
    /// its rows where the kernel computed them.
    fn writes(s: &Staged, f: &mut dyn FnMut(u64, &[u8])) {
        for (i, _) in s.inputs.iter().enumerate().filter(|(_, record)| !skipped(record)) {
            let rec = &s.scratch[BONES_RECORD * i..BONES_RECORD * (i + 1)];
            let at = s.res.at.wrapping_add((BONES_RECORD * i) as u64);
            f(at, &rec[..OUT_HEADER]);
            if rec[ROW0_LANE3..ROW0_LANE3 + 4] == NOT_COMPUTED {
                f(at.wrapping_add(OUT_BODY as u64), &rec[OUT_BODY..OUT_ROWS]);
                f(at.wrapping_add(OUT_TRANSLATION as u64), &rec[OUT_TRANSLATION..]);
            } else {
                f(at.wrapping_add(OUT_BODY as u64), &rec[OUT_BODY..]);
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
