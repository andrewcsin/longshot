//! The two blends and the rotation rows (`kernels/anim_rotations.c`), each a whole function hooked at its entry.
//!
//! - `f_814f6c60` and `f_814f7080`: one bone's animation result (48 bytes, x2), times the weight (s0), added into its
//!   blended record (the record of bone w3, signed, in the records at x1, 0x50 bytes each; its first 0x48 written).
//!   The blender (x0) chooses the scale's mode: the multiplicative one calls the library's power function and is left
//!   to the game. The angle path reads the library's sine table through its cell. Neither routine writes x0 to x3 or
//!   returns a value; the scratch registers it leaves are read by no caller.
//! - `f_814f5430`: one bone's rotation (its result at x1) as the three rows of its local matrix (48 bytes at x0), from
//!   its quaternion or its three angles (then through the library's sine and cosine coefficients, through their
//!   cells, which the hook reads on that way only, as the routine does). It returns 1 in x0.
//!
//! The game reads the result, the blender's mode byte, the table and its cell after it has written part of the record:
//! a record over any of them is left to it (the kernel's interface takes them apart). The rows are written after
//! everything is read: an overlap does not matter there.

use core::cell::{Cell, RefCell};
use core::ffi::c_int;
use std::thread::LocalKey;

use crate::guest as host;
use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::mem::overlaps;

use crate::ffi::{self, BLEND_RESULT, COEF_BYTES, RECORD_WRITTEN, ROWS_BYTES, SINCOS_BYTES};
use crate::layout::{
    BLEND_FN, BLEND_QUAT_FN, BLENDER_MODE, BLENDER_X, BONE_X, COS_COEF_CELL, KIND_QUAT, MODE_MULTIPLY, RECORD_STRIDE,
    RECORDS_X, RESULT_KIND, RESULT_ROTATION, RESULT_X, ROT_ROWS_FN, ROWS_OUT_X, ROWS_RESULT_X, ROWS_RETURNS,
    SIN_COEF_CELL, SINCOS_CELL, WEIGHT_V,
};
use crate::stats::{Piece, Reason};
use crate::whole::{self, Region, Ret, Whole};

/// A blend kernel: the result, the record (read and written), the sine table, the weight; 1 done.
pub(crate) type BlendKernel = fn(*const u8, *mut u8, *const u8, f32) -> c_int;
/// The rows kernel: the result, the rows out, the two coefficient tables; 1 done.
pub(crate) type RowsKernel = fn(*const u8, *mut u8, *const u8, *const u8) -> c_int;

fn euler(res: *const u8, rec: *mut u8, sincos: *const u8, w: f32) -> c_int {
    // SAFETY: the hook resolved each range (48, 0x48, 4096 bytes), apart; the kernel touches nothing else.
    unsafe { ffi::anim_blend_euler(res, rec, sincos, w) }
}

fn quat(res: *const u8, rec: *mut u8, sincos: *const u8, w: f32) -> c_int {
    // SAFETY: as euler's.
    unsafe { ffi::anim_blend_quat(res, rec, sincos, w) }
}

fn rows(res: *const u8, out: *mut u8, sin_coef: *const u8, cos_coef: *const u8) -> c_int {
    // SAFETY: the hook resolved each range (48, 48, 20, 20 bytes); the kernel reads all before it writes.
    unsafe { ffi::anim_rot_rows(res, out, sin_coef, cos_coef) }
}

/// The three kernels the hooks run.
#[derive(Clone, Copy)]
pub(crate) struct Kernels {
    pub euler: BlendKernel,
    pub quat: BlendKernel,
    pub rows: RowsKernel,
}

impl Kernels {
    /// The kernels of `kernels/anim_rotations.c`.
    pub const REAL: Self = Self { euler, quat, rows };
}

#[cfg(test)]
thread_local! {
    /// The kernels the hooks run (a test plants a broken one).
    pub(crate) static KERNELS: Cell<Kernels> = const { Cell::new(Kernels::REAL) };
}

fn kernels() -> Kernels {
    #[cfg(test)]
    {
        KERNELS.get()
    }
    #[cfg(not(test))]
    {
        Kernels::REAL
    }
}

/// The stack below the stack pointer a blend writes (its frame) before it reads its inputs.
const BLEND_FRAME: u64 = 0x50;

/// The record a blend writes: the records' address plus the bone's index (32-bit, signed) times the stride, 64-bit.
pub(crate) fn record_of(x: &[u64; 32]) -> u64 {
    let bone = i64::from(x[BONE_X] as u32 as i32);
    x[RECORDS_X].wrapping_add((bone as u64).wrapping_mul(RECORD_STRIDE))
}

/// A blend's staged answer: the record's address and its new bytes.
pub(crate) struct BlendStaged {
    at: u64,
    rec: [u8; RECORD_WRITTEN],
}

/// A blend's kernel on the routine's arguments.
fn blend_answer(c: &Ctx, s: &mut BlendStaged, kernel: BlendKernel) -> Result<(), Reason> {
    let x = &c.x;
    let (blender, res, rec) = (x[BLENDER_X], x[RESULT_X], record_of(x));
    let mut mode = [0];
    if !crate::read(blender.wrapping_add(BLENDER_MODE), &mut mode) {
        return Err(Reason::Range);
    }
    if mode[0] & MODE_MULTIPLY != 0 {
        return Err(Reason::Multiply);
    }
    let mut table = [0; 8];
    if !crate::read(SINCOS_CELL, &mut table) {
        return Err(Reason::Range);
    }
    let table = u64::from_le_bytes(table);
    let r = host(res, BLEND_RESULT as u64).ok_or(Reason::Range)?;
    let t = host(table, SINCOS_BYTES as u64).ok_or(Reason::Range)?;
    if !crate::read(rec, &mut s.rec) {
        return Err(Reason::Range);
    }
    let n = RECORD_WRITTEN as u64;
    if overlaps(rec, n, res, BLEND_RESULT as u64)
        || overlaps(rec, n, blender.wrapping_add(BLENDER_MODE), 1)
        || overlaps(rec, n, table, SINCOS_BYTES as u64)
        || overlaps(rec, n, SINCOS_CELL, 8)
        || overlaps(res, BLEND_RESULT as u64, table, SINCOS_BYTES as u64)
    {
        return Err(Reason::Overlap);
    }
    let w = f32::from_bits(c.vreg[WEIGHT_V][0] as u32);
    if kernel(r, s.rec.as_mut_ptr(), t, w) == 0 {
        return Err(Reason::Kernel(0));
    }
    s.at = rec;
    Ok(())
}

/// The record a blend may write, from its arguments.
fn blend_destinations(entry: &Regs) -> Vec<Region> {
    vec![Region { at: record_of(&entry.x), n: RECORD_WRITTEN, what: "the blended record", unit: 0 }]
}

thread_local! {
    static BLEND: RefCell<BlendStaged> = const { RefCell::new(BlendStaged { at: 0, rec: [0; RECORD_WRITTEN] }) };
    static BLEND_INSIDE: Cell<bool> = const { Cell::new(false) };
    static BLEND_QUAT_INSIDE: Cell<bool> = const { Cell::new(false) };
    static ROWS: RefCell<RowsStaged> = const { RefCell::new(RowsStaged { at: 0, rows: [0; ROWS_BYTES] }) };
    static ROWS_INSIDE: Cell<bool> = const { Cell::new(false) };
}

/// `f_814f6c60`.
pub(crate) struct Blend;

impl Whole for Blend {
    const PIECE: Piece = Piece::Blend;
    const FN: u64 = BLEND_FN;
    const RET: Ret = Ret::Kept;
    const FRAME: u64 = BLEND_FRAME;
    /// (unwired: installed on no site)
    fn code() -> Option<&'static native_hook::Stock> {
        None
    }
    type Staged = BlendStaged;
    fn staged() -> &'static LocalKey<RefCell<BlendStaged>> {
        &BLEND
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &BLEND_INSIDE
    }
    fn answer(c: &Ctx, s: &mut BlendStaged) -> Result<(), Reason> {
        blend_answer(c, s, kernels().euler)
    }
    fn writes(s: &BlendStaged, f: &mut dyn FnMut(u64, &[u8])) {
        f(s.at, &s.rec);
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        blend_destinations(entry)
    }
}

/// `f_814f7080`.
pub(crate) struct BlendQuat;

impl Whole for BlendQuat {
    const PIECE: Piece = Piece::BlendQuat;
    const FN: u64 = BLEND_QUAT_FN;
    const RET: Ret = Ret::Kept;
    const FRAME: u64 = BLEND_FRAME;
    /// (unwired: installed on no site)
    fn code() -> Option<&'static native_hook::Stock> {
        None
    }
    type Staged = BlendStaged;
    fn staged() -> &'static LocalKey<RefCell<BlendStaged>> {
        &BLEND
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &BLEND_QUAT_INSIDE
    }
    fn answer(c: &Ctx, s: &mut BlendStaged) -> Result<(), Reason> {
        blend_answer(c, s, kernels().quat)
    }
    fn writes(s: &BlendStaged, f: &mut dyn FnMut(u64, &[u8])) {
        f(s.at, &s.rec);
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        blend_destinations(entry)
    }
}

/// What the rows kernel is given for the coefficient tables on the quaternion way, which reads neither.
static NO_COEF: [u8; COEF_BYTES] = [0; COEF_BYTES];

/// The rows' staged answer: where they go, and their bytes.
pub(crate) struct RowsStaged {
    at: u64,
    rows: [u8; ROWS_BYTES],
}

/// `f_814f5430`.
pub(crate) struct RotRows;

impl Whole for RotRows {
    const PIECE: Piece = Piece::RotRows;
    const FN: u64 = ROT_ROWS_FN;
    const RET: Ret = Ret::Value(ROWS_RETURNS);
    /// (a leaf that touches no stack)
    const FRAME: u64 = 0;
    fn code() -> Option<&'static native_hook::Stock> {
        Some(&crate::layout::ROT_ROWS_CODE)
    }
    type Staged = RowsStaged;
    fn staged() -> &'static LocalKey<RefCell<RowsStaged>> {
        &ROWS
    }
    fn inside() -> &'static LocalKey<Cell<bool>> {
        &ROWS_INSIDE
    }
    fn answer(c: &Ctx, s: &mut RowsStaged) -> Result<(), Reason> {
        let (out, res) = (c.x[ROWS_OUT_X], c.x[ROWS_RESULT_X]);
        host(res, BLEND_RESULT as u64).ok_or(Reason::Range)?;
        // The result's bytes the routine reads, as it reads them: the kind byte, then the quaternion or the three
        // angles. The kernel takes this copy, so it goes the way the hook read; the other bytes stay zero (it reads
        // none of them).
        let mut r = [0u8; BLEND_RESULT];
        if !crate::read(res.wrapping_add(RESULT_KIND as u64), &mut r[RESULT_KIND..=RESULT_KIND]) {
            return Err(Reason::Range);
        }
        let quat = r[RESULT_KIND] & KIND_QUAT != 0;
        let rotation = &mut r[RESULT_ROTATION..RESULT_ROTATION + if quat { 16 } else { 12 }];
        if !crate::read(res.wrapping_add(RESULT_ROTATION as u64), rotation) {
            return Err(Reason::Range);
        }
        // (the coefficients' cells and tables only on the angles' way, the only one that reads them)
        let (sc, cc) = if quat {
            (NO_COEF.as_ptr(), NO_COEF.as_ptr())
        } else {
            const _: () = assert!(COS_COEF_CELL == SIN_COEF_CELL + 8);
            let mut cells = [0; 16];
            if !crate::read(SIN_COEF_CELL, &mut cells) {
                return Err(Reason::Range);
            }
            let cells = u128::from_le_bytes(cells);
            let (sa, ca) = (cells as u64, (cells >> 64) as u64);
            let sc = host(sa, COEF_BYTES as u64).ok_or(Reason::Range)?;
            let cc = host(ca, COEF_BYTES as u64).ok_or(Reason::Range)?;
            (sc.cast_const(), cc.cast_const())
        };
        // (at the float control its proof had: native_hook::fp)
        let rows = kernels().rows;
        if native_hook::fp::at_default(|| rows(r.as_ptr(), s.rows.as_mut_ptr(), sc, cc)) == 0 {
            return Err(Reason::Kernel(0));
        }
        s.at = out;
        Ok(())
    }
    fn writes(s: &RowsStaged, f: &mut dyn FnMut(u64, &[u8])) {
        f(s.at, &s.rows);
    }
    fn destinations(entry: &Regs) -> Vec<Region> {
        vec![Region { at: entry.x[ROWS_OUT_X], n: ROWS_BYTES, what: "the rows", unit: 0 }]
    }
}

/// `animation.blend` (entry, can return), first in `f_814f6c60`.
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_blend(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<Blend>(cx)
}

/// `animation.blendQuat` (entry, can return), first in `f_814f7080`.
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_blend_quat(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<BlendQuat>(cx)
}

/// `animation.rotRows` (an entry that could return; unwired: no site), first in `f_814f5430`.
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_rot_rows(cx: &mut SiteCx<'_, '_>) -> i32 {
    whole::hook::<RotRows>(cx)
}
