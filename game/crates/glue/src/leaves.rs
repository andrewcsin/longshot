//! The geometry leaves return through one output buffer and use no guest stack.

use std::cell::Cell;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use game_sites::SiteCx;
use host_sys::{Ctx, mem::range_resolver};
use native_hook::{
    Regs, Stock,
    check::{Part, seen_diff},
    mem::{hook_read, mark, overlaps},
    regs::{FPCR_NOT_PLAIN, FPSR_FLAGS, ctx},
};

use crate::{Piece, layout::*, native_enabled, stats, stats::Decline};

#[derive(Clone, Copy)]
enum Leaf {
    Box,
    Matrix,
    MatrixCopy,
    Point,
}

// Each entry's code (layout.rs: where the lengths come from). An entry answers only while no ExeFS patch of the build
// writes a byte of it; patched or unknown code runs translated (native-hook's README, "Patched code runs translated").
pub(crate) static BOX_CODE: Stock = Stock::new(&[(BOX_TRANSFORM, BOX_TRANSFORM_CODE)]);
pub(crate) static MATRIX_CODE: Stock = Stock::new(&[(MATRIX_QUAT, MATRIX_QUAT_CODE)]);
pub(crate) static MATRIX_COPY_CODE: Stock = Stock::new(&[(MATRIX_QUAT_COPY, MATRIX_QUAT_COPY_CODE)]);
pub(crate) static POINT_CODE: Stock = Stock::new(&[(QS_POINT, QS_POINT_CODE)]);

impl Leaf {
    fn piece(self) -> Piece {
        match self {
            Self::Box => Piece::Box,
            Self::Matrix | Self::MatrixCopy => Piece::MatrixQuat,
            Self::Point => Piece::QsPoint,
        }
    }

    fn code(self) -> &'static Stock {
        match self {
            Self::Box => &BOX_CODE,
            Self::Matrix => &MATRIX_CODE,
            Self::MatrixCopy => &MATRIX_COPY_CODE,
            Self::Point => &POINT_CODE,
        }
    }
}

pub(crate) type QuatKernel = unsafe extern "C" fn(*const u8, *mut u8, i32, *mut u32) -> i32;

unsafe extern "C" {
    #[link_name = "glue_aabb_80825860"]
    fn transform_box(
        transform: *const u8,
        bounds: *const u8,
        out: *mut u8,
        half: *const u8,
        bias: *const u8,
        fz: i32,
        fpsr: *mut u32,
    ) -> i32;
    #[link_name = "glue_quat_801c0d7c"]
    fn matrix_to_quaternion(matrix: *const u8, out: *mut u8, fz: i32, fpsr: *mut u32) -> i32;
    #[link_name = "glue_qst_80171890"]
    fn transform_point(
        transform: *const u8,
        point: *const u8,
        out: *mut u8,
        half: *const u8,
        fz: i32,
        fpsr: *mut u32,
    ) -> i32;
}

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
    #[cfg(test)]
    pub(crate) static QUAT: Cell<QuatKernel> = const { Cell::new(matrix_to_quaternion) };
}

struct CheckingLeaf;

impl CheckingLeaf {
    fn enter() -> Self {
        INSIDE.set(true);
        Self
    }
}

impl Drop for CheckingLeaf {
    fn drop(&mut self) {
        INSIDE.set(false);
    }
}

fn quat_kernel() -> QuatKernel {
    #[cfg(test)]
    return QUAT.get();
    #[cfg(not(test))]
    matrix_to_quaternion
}

// The outcome site owns the live context. In native mode the leaves only read that context
// and never call back into the lift, so the engine can install them directly in the slot.
pub(crate) unsafe extern "C" fn box_transform<const AB: bool>(raw: *mut Ctx) -> i32 {
    // SAFETY: the engine site passes the current guest thread's live context.
    native::<AB>(unsafe { &*raw }, Leaf::Box)
}

pub(crate) unsafe extern "C" fn matrix_quat<const AB: bool>(raw: *mut Ctx) -> i32 {
    // SAFETY: the engine site passes the current guest thread's live context.
    native::<AB>(unsafe { &*raw }, Leaf::Matrix)
}

pub(crate) unsafe extern "C" fn matrix_quat_copy<const AB: bool>(raw: *mut Ctx) -> i32 {
    // SAFETY: the engine site passes the current guest thread's live context.
    native::<AB>(unsafe { &*raw }, Leaf::MatrixCopy)
}

pub(crate) unsafe extern "C" fn qs_point<const AB: bool>(raw: *mut Ctx) -> i32 {
    // SAFETY: the engine site passes the current guest thread's live context.
    native::<AB>(unsafe { &*raw }, Leaf::Point)
}

pub(crate) fn check_box_transform(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    check(cx, Leaf::Box, BOX_TRANSFORM, &REPORTED)
}

pub(crate) fn check_matrix_quat(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    check(cx, Leaf::Matrix, MATRIX_QUAT, &REPORTED)
}

pub(crate) fn check_matrix_quat_copy(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    check(cx, Leaf::MatrixCopy, MATRIX_QUAT_COPY, &REPORTED)
}

pub(crate) fn check_qs_point(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    check(cx, Leaf::Point, QS_POINT, &REPORTED)
}

#[inline(always)]
fn native<const AB: bool>(raw: &Ctx, leaf: Leaf) -> i32 {
    if AB && !native_enabled() {
        return 0;
    }
    let piece = leaf.piece();
    if !leaf.code().is_stock() {
        return decline(piece, Decline::Patched);
    }
    let call = match Call::read(raw, leaf) {
        Ok(call) => call,
        Err(why) => return decline(piece, why),
    };
    if let Err(why) = call.run(call.out, None) {
        return decline(piece, why);
    }
    mark(call.addr, call.len as u64);
    stats::leaf_answer(piece);
    1
}

#[cold]
fn decline(piece: Piece, why: Decline) -> i32 {
    stats::call(piece, Err(why), false, false);
    0
}

fn check(cx: &mut SiteCx<'_, '_>, leaf: Leaf, function: u64, reported: &AtomicBool) -> i32 {
    if INSIDE.get() {
        // The translated leg of the outer prediction is part of the same call.
        return 0;
    }
    let piece = leaf.piece();
    if !leaf.code().is_stock() {
        return decline(piece, Decline::Patched);
    }
    // SAFETY: this is the current thread's live context, borrowed only while reading the arguments.
    let call = Call::read(unsafe { &*ctx(cx) }, leaf);
    match call {
        Ok(call) => compare(cx, piece, function, reported, &call),
        Err(why) => decline(piece, why),
    }
}

enum Input {
    Box { transform: *const u8, bounds: *const u8, bounds_addr: u64, half: *const u8, bias: *const u8 },
    Matrix(*const u8),
    Point { transform: *const u8, point: *const u8, half: *const u8 },
}

struct Call {
    input: Input,
    addr: u64,
    out: *mut u8,
    len: usize,
    fz: i32,
}

fn constants() -> Result<u64, Decline> {
    let mut bytes = [0; 8];
    if !hook_read(CONSTANTS_PTR, &mut bytes) {
        return Err(Decline::Range);
    }
    Ok(u64::from_le_bytes(bytes))
}

/// Given to the box kernel for `half` and `bias` when the box is empty, where it reads neither. Should the box
/// change before the kernel reads it, these NaNs are outside its class and it declines before writing.
static NOT_READ: [u8; PAIR_BYTES as usize] = [0, 0, 0xc0, 0x7f, 0, 0, 0xc0, 0x7f];

/// Whether the box is empty as the routine tests it (SPEC 3.1): a minimum above its maximum in lane 0, 1 or 2.
/// The routine reads the vector table only after this test, for a box that is not empty. An ordered comparison
/// is false for a NaN, as the routine's is. A subnormal compared by value can make a box empty that the
/// routine, flushing it, does not find empty: the kernel declines every subnormal bound, and a box that is not
/// empty here is not empty under flushing either, so the hook reads the table only where the routine does.
fn is_empty(bounds: *const u8) -> bool {
    // SAFETY: the box's 32 bytes were resolved, and the routine reads them first.
    let bytes = unsafe { bounds.cast::<[u8; BOX_BYTES]>().read_unaligned() };
    let lane = |i: usize| f32::from_le_bytes([bytes[4 * i], bytes[4 * i + 1], bytes[4 * i + 2], bytes[4 * i + 3]]);
    (0..3).any(|i| lane(i) > lane(i + 4))
}

impl Call {
    #[inline(always)]
    fn read(raw: &Ctx, leaf: Leaf) -> Result<Self, Decline> {
        let fpcr = raw.fpcr;
        if fpcr & FPCR_NOT_PLAIN != 0 {
            return Err(Decline::FloatControl);
        }
        let (addr, len) = match leaf {
            Leaf::Box => (raw.x[ARG_2], BOX_BYTES),
            Leaf::Matrix | Leaf::MatrixCopy | Leaf::Point => (raw.x[ARG_0], VECTOR_BYTES),
        };
        let resolve = range_resolver();
        let out = resolve(addr, len as u64).ok_or(Decline::Range)?.as_ptr();
        let (image, end) = host_sys::info::image_span();
        if addr < end && image < end && image < addr + len as u64 {
            return Err(Decline::Image);
        }
        let read = |addr, len| resolve(addr, len).map(|p| p.as_ptr().cast_const()).ok_or(Decline::Range);
        let constant = |table: u64, offset| read(table.checked_add(offset).ok_or(Decline::Range)?, PAIR_BYTES);
        let input = match leaf {
            Leaf::Box => {
                let bounds_addr = raw.x[ARG_1];
                let bounds = read(bounds_addr, BOX_BYTES as u64)?;
                let transform = read(raw.x[ARG_0], BOX_TRANSFORM_BYTES)?;
                let (half, bias) = if is_empty(bounds) {
                    (NOT_READ.as_ptr(), NOT_READ.as_ptr())
                } else {
                    let table = constants()?;
                    (constant(table, HALF)?, constant(table, BIAS)?)
                };
                Input::Box { transform, bounds, bounds_addr, half, bias }
            }
            Leaf::Matrix | Leaf::MatrixCopy => Input::Matrix(read(raw.x[ARG_1], MATRIX_BYTES)?),
            Leaf::Point => Input::Point {
                transform: read(raw.x[ARG_1], QS_TRANSFORM_BYTES)?,
                point: read(raw.x[ARG_2], VECTOR_BYTES as u64)?,
                half: constant(constants()?, HALF)?,
            },
        };
        Ok(Self { input, addr, out, len, fz: ((fpcr >> 24) & 1) as i32 })
    }

    #[inline(always)]
    fn run(&self, out: *mut u8, bounds_copy: Option<*const u8>) -> Result<(), Decline> {
        // The lift leaves the cumulative flags alone. The value for the kernel is separate from guest FPSR.
        let mut fpsr = FPSR_FLAGS;
        // The kernels leave MXCSR alone, so each runs at the default word its proof entered it at, not the game
        // thread's (FTZ and DAZ set while the guest has FZ, #2235); the caller's word comes back after. One guard a
        // call: each entry is one kernel call. Check mode's prediction runs here too; its lifted run does not.
        // SAFETY: all guest pointers were resolved for the sizes in the kernel interface. The check path
        // gives the same sizes in its scratch and preserves box/output aliasing.
        let done = native_hook::fp::at_default(|| unsafe {
            match self.input {
                Input::Box { transform, bounds, half, bias, .. } => {
                    transform_box(transform, bounds_copy.unwrap_or(bounds), out, half, bias, self.fz, &raw mut fpsr)
                }
                Input::Matrix(matrix) => quat_kernel()(matrix, out, self.fz, &raw mut fpsr),
                Input::Point { transform, point, half } => {
                    transform_point(transform, point, out, half, self.fz, &raw mut fpsr)
                }
            }
        });
        if done == 1 { Ok(()) } else { Err(Decline::Kernel) }
    }

    fn predict(&self, scratch: &mut [u8; 2 * BOX_BYTES]) -> Result<Part, Decline> {
        let mut start = self.addr;
        let mut end = start + self.len as u64;
        let mut box_offset = None;
        if let Input::Box { bounds_addr, .. } = self.input
            && overlaps(self.addr, self.len as u64, bounds_addr, BOX_BYTES as u64)
        {
            // The empty-box path reads the box between stores. Copy the union to preserve that alias.
            start = start.min(bounds_addr);
            end = end.max(bounds_addr + BOX_BYTES as u64);
            box_offset = Some((bounds_addr - start) as usize);
        }
        if !host_sys::mem::copy_out(start, &mut scratch[..(end - start) as usize]) {
            return Err(Decline::CheckUnavailable);
        }
        let buffer = scratch.as_mut_ptr();
        let out_copy = buffer.wrapping_add((self.addr - start) as usize);
        let aliased_box = box_offset.map(|offset| buffer.wrapping_add(offset).cast_const());
        self.run(out_copy, aliased_box)?;
        Ok(Part { real: self.out, buf: out_copy, n: self.len, what: "output", unit: 0 })
    }
}

#[cold]
fn compare(cx: &mut SiteCx<'_, '_>, piece: Piece, function: u64, reported: &AtomicBool, call: &Call) -> i32 {
    let mut scratch = [0; 2 * BOX_BYTES];
    let expected = match call.predict(&mut scratch) {
        Ok(expected) => expected,
        Err(why) => {
            stats::call(piece, Err(why), false, false);
            return 0;
        }
    };
    let before = Regs::of(cx);
    let ran = {
        let _inside = CheckingLeaf::enter();
        // SAFETY: this is the running site context. The re-entered callback lets the lift execute.
        unsafe { host_sys::call::run_on(ctx(cx), function) }
    };
    if !ran {
        stats::call(piece, Err(Decline::CheckUnavailable), false, false);
        return 0;
    }
    // SAFETY: these are the same resolved output bytes and the scratch is live through the comparison.
    let memory = unsafe { expected.diff() };
    // These functions return void, so the observable registers are the saved ones and FPSR.
    let registers = seen_diff(&before, &Regs::of(cx), 0);
    let mismatch = memory.is_some() || registers.is_some();
    if mismatch && !reported.swap(true, Relaxed) {
        let detail = [memory, registers].into_iter().flatten().collect::<Vec<_>>().join(", ");
        host_sys::log::info(&format!("glue: {} check mismatch at {function:#x}: {detail}", piece.name()));
    }
    stats::call(piece, Ok(()), true, mismatch);
    1
}
