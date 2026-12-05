//! The body box update of the solver's last substep (`kernels/physics_bodybox.c`): `f_817d9d80`, with what it calls
//! for the three common shape kinds (the rotation `f_80168130`; the convex vertex set's box `f_8173e2ac` and
//! `f_81746440`, the oriented box's world box `f_81a040bc` and `f_8170341c`, the segment's `f_8174bb00`). Its
//! arguments: the thread context or 0 (x0), the motion (x1), the solver's record (x2), the given box (x3), the body
//! (x4), the motion's integrated state (x5). It writes the body (192 bytes) and appends records to two streams of the
//! thread context (each block's header and the records after its used bytes), and returns nothing; its one caller
//! reads no scratch register or flag of it before writing it. Its frame (304 bytes) and its callees' are dead at its
//! return.
//!
//! The kernel declines where the game's code would call out: a block that is full (the stream allocator), the
//! continuous sweep, a null context with a record to append, any other shape routine. The hook resolves which box
//! routine the shape's type names, as the game would at the call (through the shape registry's cell), and reads the
//! physics constants block's cell and the initial bound at each call.
//!
//! The float status: the routine's saturating narrowing of its quantised margins raises QC when it saturates, a flag
//! the lift keeps; the kernel reports it and the hook ORs it into FPSR.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;

use crate::ffi::{self, BodyBoxCall, SHAPE_BOX, SHAPE_CONVEX, SHAPE_OTHER, SHAPE_SEGMENT};
use crate::layout::{
    APPEND_SLOT, BLOCK_HEADER, BLOCK_RECORDS, BODY_BODY_X, BODY_BYTES, BODY_CONTEXT_X, BODY_INLINE, BODY_MOTION_X,
    BODY_PREVIOUS_X, BODY_RECORD_X, BODY_SHAPE, BODY_STATE_X, BODYBOX_FN, BODYBOX_FRAME, CONSTANTS_CELL, CONVEX_BOX_FN,
    CTX_ENTRIES, CTX_FIRST_BLOCK, CTX_HOLDER, ENTRY_BYTES, ENTRY_WRITER, HOLDER_INDEX, INLINE_BIT, ROW_BOX_FN,
    SEGMENT_BOX_FN, SHAPE_ROW, SHAPE_TABLE_CELL, SHAPE_TYPE, WORLDBOX_FN,
};
use crate::stats::{Piece, Reason};
use crate::vbox::initial_bound;
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// Which box routine the body's shape type names (`PHYSICS_BODYBOX_SHAPE_*`), as the routine would find it (other when
/// the body's box is inline, not used then, or a read fails), and the guest ranges the lookup read outside the body
/// (the shape's type byte, the registry row's word), which must not lie where the routine writes.
fn shape_box(body: u64) -> (u32, Vec<(u64, u64)>) {
    let mut read = Vec::new();
    let mut find = || -> Option<u32> {
        let inline = crate::peek::<1>(body.wrapping_add(BODY_INLINE))?[0] & INLINE_BIT != 0;
        if inline {
            return Some(SHAPE_OTHER);
        }
        let shape = crate::peek64(body.wrapping_add(BODY_SHAPE))?;
        let ty_at = shape.wrapping_add(SHAPE_TYPE);
        let ty = u64::from(crate::peek::<1>(ty_at)?[0]);
        read.push((ty_at, 1));
        let table = crate::peek64(crate::peek64(SHAPE_TABLE_CELL)?)?;
        let word = table.wrapping_add(ty * SHAPE_ROW + ROW_BOX_FN);
        let f = crate::peek64(word)?;
        read.push((word, 8));
        Some(match f {
            CONVEX_BOX_FN => SHAPE_CONVEX,
            WORLDBOX_FN => SHAPE_BOX,
            SEGMENT_BOX_FN => SHAPE_SEGMENT,
            _ => SHAPE_OTHER,
        })
    };
    let kind = find().unwrap_or(SHAPE_OTHER);
    (kind, read)
}

/// The stream blocks a call may append to, from the thread context `context` (0: none), each with its header as the
/// call finds it: the first stream's block, and the second's when its index is not minus one and its entries are not
/// null. `None` when a word the routine would follow cannot be read here (the hook then cannot hold the kernel's
/// stores to the blocks it checked: the call runs lifted).
fn blocks(context: u64) -> Option<Vec<(u64, u32)>> {
    let mut v = Vec::new();
    if context == 0 {
        return Some(v);
    }
    let first = crate::peek64(context.wrapping_add(CTX_FIRST_BLOCK))?;
    v.push((first, crate::peek32(first)?));
    let holder = crate::peek64(context.wrapping_add(CTX_HOLDER))?;
    let index = i64::from(crate::peek::<1>(holder.wrapping_add(HOLDER_INDEX))?[0] as i8);
    let entries = crate::peek64(context.wrapping_add(CTX_ENTRIES))?;
    if index != -1 && entries != 0 {
        let writer = crate::peek64(
            entries.wrapping_add_signed(index.wrapping_mul(ENTRY_BYTES as i64)).wrapping_add(ENTRY_WRITER),
        )?;
        let second = crate::peek64(writer)?;
        if second != first {
            v.push((second, crate::peek32(second)?));
        }
    }
    Some(v)
}

/// The ranges an append to `block` (header `h`) may write: its header, and the next two record slots.
fn append_ranges(block: u64, h: u32) -> [(u64, u64); 3] {
    let at = block.wrapping_add(BLOCK_RECORDS + u64::from(h & 0xffff));
    [(block, BLOCK_HEADER as u64), (at, APPEND_SLOT as u64), (at.wrapping_add(APPEND_SLOT as u64), APPEND_SLOT as u64)]
}

/// `f_817d9d80`.
pub(crate) struct BodyBox;

impl Whole for BodyBox {
    const PIECE: Piece = Piece::BodyBox;
    const FN: u64 = BODYBOX_FN;
    const FRAME: u64 = BODYBOX_FRAME;
    const STACK: u64 = BODYBOX_FRAME;
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    fn answer(c: &Ctx) -> Result<Done, Reason> {
        let body = c.x[BODY_BODY_X];
        let init = initial_bound().ok_or(Reason::Range)?;
        // (the blocks the kernel may append to, and their headers, read here first: each append's header and
        // records must lie outside the game's image, checked before the kernel stores anything)
        let blocks = blocks(c.x[BODY_CONTEXT_X]).ok_or(Reason::Range)?;
        let writes: Vec<(u64, u64)> = core::iter::once((body, BODY_BYTES as u64))
            .chain(blocks.iter().flat_map(|&(b, h)| append_ranges(b, h)))
            .collect();
        if writes.iter().any(|&(a, n)| crate::in_image(a, n)) {
            return Err(Reason::Output);
        }
        let (shape_box, lookup) = shape_box(body);
        if lookup.iter().any(|&(a, n)| writes.iter().any(|&(w, m)| native_hook::mem::overlaps(a, n, w, m))) {
            return Err(Reason::Overlap);
        }
        let call = BodyBoxCall {
            context: c.x[BODY_CONTEXT_X],
            motion: c.x[BODY_MOTION_X],
            record: c.x[BODY_RECORD_X],
            previous: c.x[BODY_PREVIOUS_X],
            body,
            state: c.x[BODY_STATE_X],
            constants: crate::peek64(CONSTANTS_CELL).ok_or(Reason::Range)?,
            vertex_initial: [init[0], init[1], init[2]],
            shape_box,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range,
        };
        let mut raised = 0u32;
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the body and the
        // stream blocks' headers and records alone (their ranges accepted above).
        match unsafe { ffi::physics_bodybox(&call, &mut raised) } {
            1 => {
                // (the body, and each block whose header changed: its header and the records from its old end)
                let mut wrote = vec![(body, BODY_BYTES as u64)];
                for &(b, old) in &blocks {
                    let Some(new) = crate::peek32(b) else { continue };
                    if new != old {
                        let (from, to) = (u64::from(old & 0xffff), u64::from(new & 0xffff));
                        wrote.push((b, BLOCK_HEADER as u64));
                        wrote.push((b.wrapping_add(BLOCK_RECORDS + from), to.wrapping_sub(from)));
                    }
                }
                Ok(Done { x0: None, fpsr: raised & ffi::BODYBOX_QC, wrote })
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let mut v = vec![Region { at: entry.x[BODY_BODY_X], n: BODY_BYTES, what: "the body" }];
        for (b, h) in blocks(entry.x[BODY_CONTEXT_X]).unwrap_or_default() {
            let [head, s0, s1] = append_ranges(b, h);
            v.push(Region { at: head.0, n: BLOCK_HEADER, what: "a stream block's header" });
            v.push(Region { at: s0.0, n: APPEND_SLOT, what: "a stream block's next record" });
            v.push(Region { at: s1.0, n: APPEND_SLOT, what: "a stream block's next record" });
        }
        v
    }
}

/// `physics.bodyBox` (entry, can return), first in `f_817d9d80`.
pub(crate) fn on_bodybox(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<BodyBox>(cx)
}
