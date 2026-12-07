//! The oriented box's world box (`kernels/physics_worldbox.c`): `f_81a040bc`, with the transform composition
//! `f_8170341c` it calls. Its arguments: the shape (x0), the transform (x1), the box (x2). It writes the box's 32 bytes
//! and returns nothing; its scratch registers and flags are read by no caller (the shape registry's box slot, 82
//! dispatch sites, and two collision adapters). Its frame (112 bytes below the stack pointer) holds its composition
//! and saved registers: the kernel is given the stack pointer and declines an input or the box there itself. The
//! physics constants block is read through its cell at each call.
//! What the frame leaves is read by nothing after the return (its callers read the box they got back, in their own
//! frames).

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, WorldBoxCall};
use crate::layout::{
    BOX_BYTES, CONSTANTS_CELL, WORLDBOX_BOX_X, WORLDBOX_CODE, WORLDBOX_FN, WORLDBOX_SHAPE_X, WORLDBOX_TRANSFORM_X,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// Whether f_81a040bc and f_8170341c are the game's own (layout.rs's `WORLDBOX_CODE`).
pub(crate) static STOCK: Stock = Stock::new(&WORLDBOX_CODE);

/// `f_81a040bc`.
pub(crate) struct WorldBox;

impl Whole for WorldBox {
    const PIECE: Piece = Piece::WorldBox;
    const FN: u64 = WORLDBOX_FN;
    /// (the kernel is given the stack pointer: it declines the frame's overlaps itself)
    const FRAME: u64 = 0;
    /// (its frame: 112 bytes)
    const STACK: u64 = 112;
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn stock() -> Option<&'static Stock> {
        Some(&STOCK)
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let call = WorldBoxCall {
            shape: c.x[WORLDBOX_SHAPE_X],
            transform: c.x[WORLDBOX_TRANSFORM_X],
            box_: c.x[WORLDBOX_BOX_X],
            constants: crate::read64::<CHECK, false>(CONSTANTS_CELL).ok_or(Reason::Range)?,
            stack_top: c.x[31],
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
            writable: crate::store::<CHECK>,
        };
        let mut raised = 0u32;
        // The kernel leaves MXCSR alone: it runs at the default word its proof had, the game thread's put back after.
        // SAFETY: the call's resolvers check every guest range the kernel touches; a done call writes the box alone.
        match native_hook::fp::at_default(|| unsafe { ffi::physics_worldbox(&call, &mut raised) }) {
            1 => {
                whole::mark::<CHECK>(call.box_, BOX_BYTES as u64);
                Ok(Done::default())
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[WORLDBOX_BOX_X], n: BOX_BYTES, what: "the box" }]
    }
}

/// `physics.worldBox` (entry, can return), first in `f_81a040bc`.
pub(crate) fn on_worldbox(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<WorldBox>(cx)
}
