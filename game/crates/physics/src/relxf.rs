//! The relative placement (`kernels/physics_relxf.c`): `f_817036a0`, a leaf with no frame. Its arguments: the result
//! (x0), the reference transform (x1), the subject transform (x2). It writes the result's 80 bytes and returns
//! nothing; its scratch registers and flags are read by no caller (five calls, each passing the result on to the next
//! shape callback).

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, RelXfCall};
use crate::layout::{RELXF_CODE, RELXF_FN, RELXF_REFERENCE_X, RELXF_RESULT_BYTES, RELXF_RESULT_X, RELXF_SUBJECT_X};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// Whether f_817036a0 is the game's own (layout.rs's `RELXF_CODE`).
pub(crate) static STOCK: Stock = Stock::new(&RELXF_CODE);

/// `f_817036a0`.
pub(crate) struct RelXf;

impl Whole for RelXf {
    const PIECE: Piece = Piece::RelXf;
    const FN: u64 = RELXF_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    const OUTPUT: Option<(usize, u64)> = Some((RELXF_RESULT_X, RELXF_RESULT_BYTES as u64));
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn stock() -> Option<&'static Stock> {
        Some(&STOCK)
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let call = RelXfCall {
            result: c.x[RELXF_RESULT_X],
            reference: c.x[RELXF_REFERENCE_X],
            subject: c.x[RELXF_SUBJECT_X],
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
        };
        let mut raised = 0u32;
        // The kernel only ORs FTZ and DAZ into the caller's MXCSR under FZ: it runs from the default word its proof had,
        // the game thread's put back after.
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the result alone.
        match native_hook::fp::at_default(|| unsafe { ffi::physics_relxf(&call, &mut raised) }) {
            1 => {
                whole::mark::<CHECK>(call.result, RELXF_RESULT_BYTES as u64);
                Ok(Done::default())
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[RELXF_RESULT_X], n: RELXF_RESULT_BYTES, what: "the placement" }]
    }
}

/// `physics.relXf` (entry, can return), first in `f_817036a0`.
pub(crate) fn on_relxf(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<RelXf>(cx)
}
