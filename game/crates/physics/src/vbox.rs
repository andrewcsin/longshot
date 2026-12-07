//! The convex vertex set's box (`kernels/physics_vbox.c`): `f_81746440`, a leaf with no frame. Its arguments: the
//! vertex array's descriptor (x0), the transform (x1), the box (x2). It writes the box's 32 bytes and returns nothing;
//! its scratch registers and flags are read by no caller (two calls, from the convex shape's box routines). The
//! initial bound it starts from is the module's data, read at each call.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, VBoxCall};
use crate::layout::{BOX_BYTES, INITIAL_BOUND, VBOX_BOX_X, VBOX_CODE, VBOX_DESCRIPTOR_X, VBOX_FN, VBOX_TRANSFORM_X};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// Whether f_81746440 is the game's own (layout.rs's `VBOX_CODE`).
pub(crate) static STOCK: Stock = Stock::new(&VBOX_CODE);

/// The initial bound's four words (16 bytes of the module's data), as the kernels take them.
pub(crate) fn initial_bound<const CHECK: bool, const FRAMED: bool>() -> Option<[u32; 4]> {
    crate::read::<CHECK, FRAMED, 16>(INITIAL_BOUND)
        .map(|b| core::array::from_fn(|i| u32::from_le_bytes([b[4 * i], b[4 * i + 1], b[4 * i + 2], b[4 * i + 3]])))
}

/// `f_81746440`.
pub(crate) struct VBox;

impl Whole for VBox {
    const PIECE: Piece = Piece::VertexBox;
    const FN: u64 = VBOX_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    const OUTPUT: Option<(usize, u64)> = Some((VBOX_BOX_X, BOX_BYTES as u64));
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn stock() -> Option<&'static Stock> {
        Some(&STOCK)
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let call = VBoxCall {
            descriptor: c.x[VBOX_DESCRIPTOR_X],
            transform: c.x[VBOX_TRANSFORM_X],
            box_: c.x[VBOX_BOX_X],
            initial: initial_bound::<CHECK, false>().ok_or(Reason::Range)?,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
        };
        let mut raised = 0u32;
        // The kernel keeps the caller's MXCSR rounding (it masks the exceptions and clears FTZ and DAZ): it runs at the
        // default word its proof had, the game thread's put back after.
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the box alone.
        match native_hook::fp::at_default(|| unsafe { ffi::physics_vbox(&call, &mut raised) }) {
            1 => {
                whole::mark::<CHECK>(call.box_, BOX_BYTES as u64);
                Ok(Done::default())
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[VBOX_BOX_X], n: BOX_BYTES, what: "the box" }]
    }
}

/// `physics.vertexBox` (entry, can return), first in `f_81746440`.
pub(crate) fn on_vbox(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<VBox>(cx)
}
