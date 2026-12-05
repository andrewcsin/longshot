//! The small convex shape's support point (`kernels/physics_support.c`): `f_817472e0`, a leaf with no frame. Its
//! arguments: the vertex array's descriptor (x0), the direction (x1), the result (x2). It writes the result's 16 bytes
//! (the point and its label) and returns nothing; its scratch registers and flags are read by no caller (reached by a
//! tail branch from the shape's support thunk, which the shape registry's slot and the collision records call).
//!
//! The kernel is given the module's tables as they are at the call: the four initial labels and the eight triangle
//! choices (copied), the padding and round blocks (through their cells). The grouping policy (four bytes, by the
//! count's low two bits) is the module's read-only data, which no code of the game writes: the kernel does the policy
//! the game ships. The hook tells it the policy is that one (`grouping_verified`) when the four bytes are as they were
//! at the run's first support call, so a policy changed while the game runs falls through to the lifted routine. The
//! hook holds no copy of the game's bytes: a code mod (an ExeFS patch) that changes them before the run is a code mod
//! that patches the routine (the crate's README: what a code mod meets).

use core::cell::Cell;
use core::sync::atomic::{AtomicU64, Ordering::Relaxed};
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;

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

/// The grouping policy's four bytes at the run's first support call ([`UNSEEN`] until then).
pub(crate) static GROUPING_SEEN: AtomicU64 = AtomicU64::new(UNSEEN);
pub(crate) const UNSEEN: u64 = u64::MAX;

/// Whether the policy's bytes `live` are those of the run's first call (the first call's are).
fn grouping_unchanged(live: [u8; 4]) -> bool {
    let live = u64::from(u32::from_le_bytes(live));
    match GROUPING_SEEN.compare_exchange(UNSEEN, live, Relaxed, Relaxed) {
        Ok(_) => true,
        Err(first) => first == live,
    }
}

/// The tables the kernel is given, read now; `None` when one cannot be read.
fn tables() -> Option<SupportTables> {
    let labels = crate::peek::<16>(SUPPORT_LABELS)?;
    let three = crate::peek::<8>(SUPPORT_THREE_WAY)?;
    let grouping = crate::peek::<4>(SUPPORT_GROUPING)?;
    Some(SupportTables {
        padding_block: crate::peek64(CONSTANTS_CELL)?,
        round_block: crate::peek64(SUPPORT_ROUND_CELL)?,
        first_label: core::array::from_fn(|i| {
            u32::from_le_bytes([labels[4 * i], labels[4 * i + 1], labels[4 * i + 2], labels[4 * i + 3]])
        }),
        three_way: three.map(|b| b as i8),
        grouping_verified: u32::from(grouping_unchanged(grouping)),
    })
}

/// `f_817472e0`.
pub(crate) struct Support;

impl Whole for Support {
    const PIECE: Piece = Piece::Support;
    const FN: u64 = SUPPORT_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx) -> Result<Done, Reason> {
        let call = SupportCall {
            descriptor: c.x[SUPPORT_DESCRIPTOR_X],
            direction: c.x[SUPPORT_DIRECTION_X],
            result: c.x[SUPPORT_RESULT_X],
            tables: tables().ok_or(Reason::Range)?,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range,
        };
        let mut raised = 0u32;
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the result alone.
        match unsafe { ffi::physics_support(&call, &mut raised) } {
            1 => Ok(Done::default()),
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
