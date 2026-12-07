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
use native_hook::{Regs, Stock};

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

/// Which box routine the body's shape type names, and the two lookup ranges outside the body that must
/// not overlap its writes. Inline bodies need no shape lookup.
fn shape_box<const CHECK: bool>(body: u64) -> Option<(u32, [(u64, u64); 2])> {
    let inline = crate::read::<CHECK, true, 1>(body.wrapping_add(BODY_INLINE))?[0] & INLINE_BIT != 0;
    if inline {
        return Some((SHAPE_OTHER, [(0, 0); 2]));
    }
    let shape = crate::read64::<CHECK, true>(body.wrapping_add(BODY_SHAPE))?;
    let ty_at = shape.wrapping_add(SHAPE_TYPE);
    let ty = u64::from(crate::read::<CHECK, true, 1>(ty_at)?[0]);
    let table = crate::read64::<CHECK, true>(crate::read64::<CHECK, true>(SHAPE_TABLE_CELL)?)?;
    let word = table.wrapping_add(ty * SHAPE_ROW + ROW_BOX_FN);
    let kind = match crate::read64::<CHECK, true>(word)? {
        CONVEX_BOX_FN => SHAPE_CONVEX,
        WORLDBOX_FN => SHAPE_BOX,
        SEGMENT_BOX_FN => SHAPE_SEGMENT,
        _ => SHAPE_OTHER,
    };
    Some((kind, [(ty_at, 1), (word, 8)]))
}

/// The stream blocks a call may append to and their original headers. Decline if a word the routine
/// would follow cannot be read, since the kernel must only store to blocks already checked here.
///
/// The routine follows each stream only on the path that appends to it (SPEC.md section 8: the first when the shape
/// box is not held, the second when the grown box does not meet the given box), which is not known before the kernel
/// runs. So every word here is probed ([`crate::probe`]: copied without faulting, nothing committed), never loaded
/// as the routine would: a block or holder the routine would not touch on this call can sit on a page the hook must
/// not fault on. A probe that fails declines the call.
fn blocks<const CHECK: bool, const FRAMED: bool>(context: u64) -> Option<[Option<(u64, u32)>; 2]> {
    if context == 0 {
        return Some([None, None]);
    }
    let first = crate::probe64::<CHECK, FRAMED>(context.wrapping_add(CTX_FIRST_BLOCK))?;
    let first_header = crate::probe32::<CHECK, FRAMED>(first)?;
    // Both pointer fields are read on this path and occupy adjacent guest words.
    const _: () = assert!(CTX_ENTRIES == CTX_HOLDER + 8);
    let pair = crate::probe::<CHECK, FRAMED, 16>(context.wrapping_add(CTX_HOLDER))?;
    let (holder, entries) = pair.split_at(8);
    let holder = u64::from_le_bytes(holder.try_into().unwrap());
    let entries = u64::from_le_bytes(entries.try_into().unwrap());
    let index = i64::from(crate::probe::<CHECK, FRAMED, 1>(holder.wrapping_add(HOLDER_INDEX))?[0] as i8);
    let mut other = None;
    if index != -1 && entries != 0 {
        let writer = crate::probe64::<CHECK, FRAMED>(
            entries.wrapping_add_signed(index.wrapping_mul(ENTRY_BYTES as i64)).wrapping_add(ENTRY_WRITER),
        )?;
        let second = crate::probe64::<CHECK, FRAMED>(writer)?;
        if second != first {
            other = Some((second, crate::probe32::<CHECK, FRAMED>(second)?));
        }
    }
    Some([Some((first, first_header)), other])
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
    /// (not wired: lib.rs's `UNWIRED`)
    fn stock() -> Option<&'static Stock> {
        None
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let body = c.x[BODY_BODY_X];
        // (the blocks the kernel may append to, and their headers, probed here first: each append's header and
        // records must lie outside the game's image, checked before the kernel stores anything)
        let blocks = blocks::<CHECK, true>(c.x[BODY_CONTEXT_X]).ok_or(Reason::Range)?;
        let writes = || {
            core::iter::once((body, BODY_BYTES as u64)).chain(blocks.iter().flatten().flat_map(|&(b, h)| {
                let [head, first, _] = append_ranges(b, h);
                [head, (first.0, 2 * first.1)]
            }))
        };
        let image = crate::Image::load();
        if writes().any(|(a, n)| image.overlaps(a, n)) {
            return Err(Reason::Output);
        }
        let (shape_box, lookup) = shape_box::<CHECK>(body).ok_or(Reason::Range)?;
        if lookup.iter().any(|&(a, n)| n != 0 && writes().any(|(w, m)| native_hook::mem::overlaps(a, n, w, m))) {
            return Err(Reason::Overlap);
        }
        // (the initial bound only for the convex vertex set, whose box routine reads it; no other kind uses it)
        let init =
            if shape_box == SHAPE_CONVEX { initial_bound::<CHECK, true>().ok_or(Reason::Range)? } else { [0; 4] };
        let call = BodyBoxCall {
            context: c.x[BODY_CONTEXT_X],
            motion: c.x[BODY_MOTION_X],
            record: c.x[BODY_RECORD_X],
            previous: c.x[BODY_PREVIOUS_X],
            body,
            state: c.x[BODY_STATE_X],
            constants: crate::read64::<CHECK, true>(CONSTANTS_CELL).ok_or(Reason::Range)?,
            vertex_initial: [init[0], init[1], init[2]],
            shape_box,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, true>,
        };
        let mut raised = 0u32;
        // SAFETY: the call's resolver checks every guest range the kernel touches; a done call writes the body and the
        // stream blocks' headers and records alone (their ranges accepted above).
        match unsafe { ffi::physics_bodybox(&call, &mut raised) } {
            1 => {
                if !CHECK {
                    whole::mark::<CHECK>(body, BODY_BYTES as u64);
                    // The kernel has committed its stores. Use the changed headers only to mark the appended records.
                    for &(b, old) in blocks.iter().flatten() {
                        let Some(new) = crate::probe32::<CHECK, true>(b) else { continue };
                        if new != old {
                            let (from, to) = (u64::from(old & 0xffff), u64::from(new & 0xffff));
                            whole::mark::<CHECK>(b, BLOCK_HEADER as u64);
                            whole::mark::<CHECK>(b.wrapping_add(BLOCK_RECORDS + from), to.wrapping_sub(from));
                        }
                    }
                }
                Ok(Done { x0: None, fpsr: raised & ffi::BODYBOX_QC })
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let mut v = vec![Region { at: entry.x[BODY_BODY_X], n: BODY_BYTES, what: "the body" }];
        for (b, h) in blocks::<true, false>(entry.x[BODY_CONTEXT_X]).unwrap_or_default().into_iter().flatten() {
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
