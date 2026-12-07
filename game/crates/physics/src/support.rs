//! The small convex shape's support point (`kernels/physics_support.c`): `f_817472e0`, a leaf with no frame. Its
//! arguments: the vertex array's descriptor (x0), the direction (x1), the result (x2). It writes the result's 16 bytes
//! (the point and its label) and returns nothing; its scratch registers and flags are read by no caller (reached by a
//! tail branch from the shape's support thunk, which the shape registry's slot and the collision records call).
//!
//! The kernel is given the module's tables as they are at the call: the four initial labels and the eight triangle
//! choices (copied), the padding and round blocks (through their cells). The grouping policy (four bytes, by the
//! count's low two bits) is the module's read-only data, which no code of the game writes: the kernel does the policy
//! the game ships. The hook tells it the policy is that one (`grouping_verified`) when the host says no ExeFS patch of
//! the build writes any of the four bytes (`host_sys::info::exefs_overlaps`); a patched policy, or a host that cannot
//! tell, runs the routine lifted. The hook holds no copy of the game's bytes.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, SupportCall, SupportTables};
use crate::layout::{
    CONSTANTS_CELL, SUPPORT_DESCRIPTOR_X, SUPPORT_DIRECTION_X, SUPPORT_FN, SUPPORT_GROUPING, SUPPORT_LABELS,
    SUPPORT_RESULT_BYTES, SUPPORT_RESULT_X, SUPPORT_ROUND_CELL, SUPPORT_THREE_WAY,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// The grouping policy's bytes.
const GROUPING_BYTES: u64 = 4;

/// The tables the kernel is given, read now; why the call runs lifted when one cannot be read or the policy may be
/// patched.
fn tables<const CHECK: bool>() -> Result<SupportTables, Reason> {
    if host_sys::info::exefs_overlaps(&[(SUPPORT_GROUPING, GROUPING_BYTES)]) != Some(false) {
        return Err(Reason::Patched);
    }
    let read = || -> Option<SupportTables> {
        let labels = crate::read::<CHECK, false, 16>(SUPPORT_LABELS)?;
        let three = crate::read::<CHECK, false, 8>(SUPPORT_THREE_WAY)?;
        crate::read::<CHECK, false, 4>(SUPPORT_GROUPING)?;
        Some(SupportTables {
            padding_block: crate::read64::<CHECK, false>(CONSTANTS_CELL)?,
            round_block: crate::read64::<CHECK, false>(SUPPORT_ROUND_CELL)?,
            first_label: core::array::from_fn(|i| {
                u32::from_le_bytes([labels[4 * i], labels[4 * i + 1], labels[4 * i + 2], labels[4 * i + 3]])
            }),
            three_way: three.map(|b| b as i8),
            grouping_verified: 1,
        })
    };
    read().ok_or(Reason::Range)
}

/// `f_817472e0`.
pub(crate) struct Support;

impl Whole for Support {
    const PIECE: Piece = Piece::Support;
    const FN: u64 = SUPPORT_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    const OUTPUT: Option<(usize, u64)> = Some((SUPPORT_RESULT_X, SUPPORT_RESULT_BYTES as u64));
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    /// (not wired: lib.rs's `UNWIRED`)
    fn stock() -> Option<&'static Stock> {
        None
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let call = SupportCall {
            descriptor: c.x[SUPPORT_DESCRIPTOR_X],
            direction: c.x[SUPPORT_DIRECTION_X],
            result: c.x[SUPPORT_RESULT_X],
            tables: tables::<CHECK>()?,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
        };
        let mut raised = 0u32;
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the result alone.
        match unsafe { ffi::physics_support(&call, &mut raised) } {
            1 => {
                whole::mark::<CHECK>(call.result, SUPPORT_RESULT_BYTES as u64);
                Ok(Done::default())
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[SUPPORT_RESULT_X], n: SUPPORT_RESULT_BYTES, what: "the support point" }]
    }
}

/// `physics.support` (entry, can return), first in `f_817472e0`.
pub(crate) fn on_support(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Support>(cx)
}
