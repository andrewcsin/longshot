//! The geometry leaves return through one output buffer and use no guest stack.

use std::cell::Cell;
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use game_sites::SiteCx;
use native_hook::{
    Mode, Regs,
    check::{Part, seen_diff},
    mem::{host, mark, overlaps, span},
    regs::{FPCR_NOT_PLAIN, FPSR_FLAGS, ctx},
};

use crate::{Piece, layout::*, mode_at_call, native_enabled, stats, stats::Decline};

#[derive(Clone, Copy)]
enum Leaf {
    Box,
    Matrix,
    Point,
}

impl Leaf {
    fn piece(self) -> Piece {
        match self {
            Self::Box => Piece::Box,
            Self::Matrix => Piece::MatrixQuat,
            Self::Point => Piece::QsPoint,
        }
    }
}

type QuatKernel = unsafe extern "C" fn(*const u8, *mut u8, i32, *mut u32) -> i32;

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

pub(crate) fn box_transform(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    entry(cx, Leaf::Box, BOX_TRANSFORM, &REPORTED)
}

pub(crate) fn matrix_quat(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    entry(cx, Leaf::Matrix, MATRIX_QUAT, &REPORTED)
}

pub(crate) fn matrix_quat_copy(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    entry(cx, Leaf::Matrix, MATRIX_QUAT_COPY, &REPORTED)
}

pub(crate) fn qs_point(cx: &mut SiteCx<'_, '_>) -> i32 {
    static REPORTED: AtomicBool = AtomicBool::new(false);
    entry(cx, Leaf::Point, QS_POINT, &REPORTED)
}

fn entry(cx: &mut SiteCx<'_, '_>, leaf: Leaf, function: u64, reported: &AtomicBool) -> i32 {
    let mode = mode_at_call();
    if mode == Mode::Off || (mode == Mode::On && !native_enabled()) {
        return 0;
    }
    if mode == Mode::Check && INSIDE.get() {
        // The translated leg of the outer prediction is part of the same call.
        return 0;
    }
    let piece = leaf.piece();
    let call = match Call::read(cx, leaf) {
        Ok(call) => call,
        Err(why) => {
            stats::call(piece, Err(why), false, false);
            return 0;
        }
    };
    if mode == Mode::Check {
        return compare(cx, piece, function, reported, &call);
    }
    let result = call.run(call.out, None);
    if result.is_ok() {
        mark(call.addr, call.len as u64);
    }
    stats::call(piece, result, false, false);
    i32::from(result.is_ok())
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

fn read(addr: u64, len: u64) -> Result<*const u8, Decline> {
    host(addr, len).map(<*mut u8>::cast_const).ok_or(Decline::Range)
}

fn constants() -> Result<u64, Decline> {
    Ok(span(CONSTANTS_PTR, 8).ok_or(Decline::Range)?.ld64(0))
}

fn constant(table: u64, offset: u64) -> Result<*const u8, Decline> {
    read(table.checked_add(offset).ok_or(Decline::Range)?, PAIR_BYTES)
}

impl Call {
    fn read(cx: &mut SiteCx<'_, '_>, leaf: Leaf) -> Result<Self, Decline> {
        let guest = cx.guest();
        // SAFETY: the current thread's site context, which remains live throughout the callback.
        let fpcr = unsafe { (*guest.as_raw()).fpcr };
        if fpcr & FPCR_NOT_PLAIN != 0 {
            return Err(Decline::FloatControl);
        }
        let (addr, len) = match leaf {
            Leaf::Box => (guest.x(ARG_2), BOX_BYTES),
            Leaf::Matrix | Leaf::Point => (guest.x(ARG_0), VECTOR_BYTES),
        };
        let out = host(addr, len as u64).ok_or(Decline::Range)?;
        let (image, end) = host_sys::info::image_span();
        if image < end && addr < end && image < addr + len as u64 {
            return Err(Decline::Image);
        }
        let input = match leaf {
            Leaf::Box => {
                let table = constants()?;
                let bounds_addr = guest.x(ARG_1);
                Input::Box {
                    transform: read(guest.x(ARG_0), BOX_TRANSFORM_BYTES)?,
                    bounds: read(bounds_addr, BOX_BYTES as u64)?,
                    bounds_addr,
                    half: constant(table, HALF)?,
                    bias: constant(table, BIAS)?,
                }
            }
            Leaf::Matrix => Input::Matrix(read(guest.x(ARG_1), MATRIX_BYTES)?),
            Leaf::Point => Input::Point {
                transform: read(guest.x(ARG_1), QS_TRANSFORM_BYTES)?,
                point: read(guest.x(ARG_2), VECTOR_BYTES as u64)?,
                half: constant(constants()?, HALF)?,
            },
        };
        Ok(Self { input, addr, out, len, fz: ((fpcr >> 24) & 1) as i32 })
    }

    fn run(&self, out: *mut u8, bounds_copy: Option<*const u8>) -> Result<(), Decline> {
        // The lift leaves the cumulative flags alone. The value for the kernel is separate from guest FPSR.
        let mut fpsr = FPSR_FLAGS;
        // SAFETY: all guest pointers were resolved for the sizes in the kernel interface. The check path
        // gives the same sizes in its scratch and preserves box/output aliasing.
        let done = unsafe {
            match self.input {
                Input::Box { transform, bounds, half, bias, .. } => {
                    transform_box(transform, bounds_copy.unwrap_or(bounds), out, half, bias, self.fz, &raw mut fpsr)
                }
                Input::Matrix(matrix) => quat_kernel()(matrix, out, self.fz, &raw mut fpsr),
                Input::Point { transform, point, half } => {
                    transform_point(transform, point, out, half, self.fz, &raw mut fpsr)
                }
            }
        };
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
