//! The narrow phase's triangle set-up (`kernels/physics_triangle.c`): `f_80171a90`, a leaf with no frame. Its
//! arguments: the collision work buffer (x0), the triangle shape (x1). It writes the shape's vertex, plane and mark
//! arrays and four of its fields, and returns the shape's address in x0, which every one of its 40 callers reads; its
//! other scratch registers and flags are read by none of them before writing them.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::{Regs, Stock};

use crate::ffi::{self, TriangleCall};
use crate::layout::{
    MARK_BYTES_WRITTEN, MARKS_BYTES, MARKS_FROM, PLANES_BYTES, SHAPE_FIELDS, SHAPE_FIELDS_BYTES, SHAPE_MARKS,
    SHAPE_PLANES, SHAPE_VERTICES, SHAPE_WRITTEN, TRIANGLE_FN, TRIANGLE_SHAPE_X, TRIANGLE_UNIT, TRIANGLE_WORK_X,
    VERTICES_BYTES,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Done, Region, Whole};

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_80171a90`.
pub(crate) struct Triangle;

/// The array named by a displacement field. Zero means no array; an unreadable field declines the call.
fn array<const CHECK: bool>(field: u64) -> Result<Option<u64>, Reason> {
    let d = crate::read32::<CHECK, false>(field).ok_or(Reason::Range)? as i32;
    Ok((d != 0).then(|| field.wrapping_add_signed(i64::from(d))))
}

impl Whole for Triangle {
    const PIECE: Piece = Piece::Triangle;
    const FN: u64 = TRIANGLE_FN;
    /// (a leaf with no frame)
    const FRAME: u64 = 0;
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &INSIDE
    }
    /// (not wired: lib.rs's `UNWIRED`)
    fn stock() -> Option<&'static Stock> {
        None
    }
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
        let shape = c.x[TRIANGLE_SHAPE_X];
        // (the arrays as the call finds them: the kernel writes no displacement)
        let vertices = array::<CHECK>(shape.wrapping_add(SHAPE_VERTICES))?;
        let planes = array::<CHECK>(shape.wrapping_add(SHAPE_PLANES))?;
        let marks = array::<CHECK>(shape.wrapping_add(SHAPE_MARKS))?;
        let call = TriangleCall {
            work: c.x[TRIANGLE_WORK_X],
            shape,
            unit: TRIANGLE_UNIT,
            flush_to_zero: crate::fz(c.fpcr),
            status_already_set: crate::FPSR_IN,
            range: crate::range::<CHECK, false>,
            writable: crate::store::<CHECK>,
        };
        let mut raised = 0u32;
        // SAFETY: the call's resolvers check every guest range the kernel touches; a done call writes the arrays and
        // the shape's fields alone.
        match unsafe { ffi::physics_triangle(&call, &mut raised) } {
            1 => {
                for (off, n) in SHAPE_WRITTEN {
                    whole::mark::<CHECK>(shape.wrapping_add(off), n);
                }
                if let Some(a) = vertices {
                    whole::mark::<CHECK>(a, VERTICES_BYTES as u64);
                }
                if let Some(a) = planes {
                    whole::mark::<CHECK>(a, PLANES_BYTES as u64);
                }
                if let Some(m) = marks {
                    for off in MARK_BYTES_WRITTEN {
                        whole::mark::<CHECK>(m.wrapping_add(off), 1);
                    }
                }
                Ok(Done { x0: Some(shape), fpsr: 0 })
            }
            why => Err(Reason::Kernel(-why)),
        }
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        let shape = entry.x[TRIANGLE_SHAPE_X];
        let mut v =
            vec![Region { at: shape.wrapping_add(SHAPE_FIELDS), n: SHAPE_FIELDS_BYTES, what: "the shape's fields" }];
        if let Ok(Some(a)) = array::<true>(shape.wrapping_add(SHAPE_VERTICES)) {
            v.push(Region { at: a, n: VERTICES_BYTES, what: "the vertex array" });
        }
        if let Ok(Some(a)) = array::<true>(shape.wrapping_add(SHAPE_PLANES)) {
            v.push(Region { at: a, n: PLANES_BYTES, what: "the plane array" });
        }
        if let Ok(Some(a)) = array::<true>(shape.wrapping_add(SHAPE_MARKS)) {
            v.push(Region { at: a.wrapping_add(MARKS_FROM), n: MARKS_BYTES, what: "the marks" });
        }
        v
    }
}

/// `physics.triangle` (entry, can return), first in `f_80171a90`.
pub(crate) fn on_triangle(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Triangle>(cx)
}
