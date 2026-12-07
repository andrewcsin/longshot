//! The EPA points' box (`kernels/physics_epabox.c`): `f_8170a4e0`, a leaf with no frame. Its arguments: the points
//! (x0), their count (w1, signed), the transform (x2), the box (x3). It writes the box's 32 bytes and returns nothing;
//! its scratch registers and flags are read by no caller (one call). The initial bound it starts from is the module's
//! data, read at each call.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, EpaBoxCall};
use crate::layout::{BOX_BYTES, EPA_BOX_X, EPA_COUNT_X, EPA_POINTS_X, EPA_TRANSFORM_X, EPABOX_CODE, EPABOX_FN};
use crate::stats::{Piece, Reason};
use crate::vbox::initial_bound;
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// Whether f_8170a4e0 is the game's own (layout.rs's `EPABOX_CODE`).
pub(crate) static STOCK: Stock = Stock::new(&EPABOX_CODE);

/// `f_8170a4e0`.
pub(crate) struct EpaBox;

impl Whole for EpaBox {
    const PIECE: Piece = Piece::EpaBox;
    const FN: u64 = EPABOX_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    const OUTPUT: Option<(usize, u64)> = Some((EPA_BOX_X, BOX_BYTES as u64));
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn stock() -> Option<&'static Stock> {
        Some(&STOCK)
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let call = EpaBoxCall {
            points: c.x[EPA_POINTS_X],
            transform: c.x[EPA_TRANSFORM_X],
            box_: c.x[EPA_BOX_X],
            count: c.x[EPA_COUNT_X] as u32 as i32,
            initial: initial_bound::<CHECK, false>().ok_or(Reason::Range)?,
            flush_to_zero: crate::fz(c.fpcr) as core::ffi::c_int,
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
        };
        let mut raised = 0u32;
        // (no float guard: the kernel sets the whole MXCSR word itself, 0x1F80 or under FZ 0x1FC0, before its first float
        // operation, and puts the caller's back)
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the box alone.
        match unsafe { ffi::physics_epabox(&call, &mut raised) } {
            1 => {
                whole::mark::<CHECK>(call.box_, BOX_BYTES as u64);
                Ok(Done::default())
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[EPA_BOX_X], n: BOX_BYTES, what: "the box" }]
    }
}

/// `physics.epaBox` (entry, can return), first in `f_8170a4e0`.
pub(crate) fn on_epabox(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<EpaBox>(cx)
}
