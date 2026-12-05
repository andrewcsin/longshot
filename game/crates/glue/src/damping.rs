//! The loop after the game's two power calls. The kernel returns the length of a prefix of particles.

use core::{
    cell::{Cell, RefCell},
    ffi::c_void,
    ptr::null_mut,
};
use std::sync::atomic::{AtomicBool, Ordering::Relaxed};

use game_sites::SiteCx;
use native_hook::{
    Mode, Regs,
    check::kept_diff,
    mem::{host, mark, span},
    regs::{FPCR_NOT_PLAIN, ctx},
};

use crate::{Piece, layout::damping::*, mode_at_call, native_enabled, stats, stats::Decline};

const RANGE: i32 = -1;
const ALIAS: i32 = -2;
const BAD_COUNT: i32 = -3;
const NARROW: i32 = -5;
const DONE: i32 = 1;
const PIECE: Piece = Piece::Damping;
const COPY_CHUNK_BYTES: usize = 64 * 1024;
static REPORTED: AtomicBool = AtomicBool::new(false);

const STEP_POINTERS: [usize; 4] = [VELOCITY, WEIGHT, POSITION, PREVIOUS];
// Registers that pass through the continuation, including the frame, before the epilogue restores its saved values.
const FRAME_REGS: u32 = (0x7ff << VELOCITY) | (1 << STACK);

#[repr(C)]
pub(crate) struct Call {
    velocity: u64,
    weight: u64,
    position: u64,
    previous: u64,
    settings: u64,
    stack: u64,
    count: u32,
    blend: u32,
    anchor: [u32; 3],
    inv_step: u32,
    neg_strength: u32,
    radius_floor: u32,
    power_a: u32,
    power_b: u32,
    flush_to_zero: u32,
    read: extern "C" fn(u64, u64) -> *const c_void,
    write: extern "C" fn(u64, u64) -> *mut c_void,
}

type Kernel = unsafe extern "C" fn(*const Call, *mut u32) -> i32;

unsafe extern "C" {
    fn glue_damping(call: *const Call, processed: *mut u32) -> i32;
}

thread_local! {
    #[cfg(test)]
    pub(crate) static KERNEL: Cell<Kernel> = const { Cell::new(glue_damping) };
    static COPY: Cell<Option<CopyRange>> = const { Cell::new(None) };
    static CHECKS: RefCell<Vec<Invocation>> = const { RefCell::new(Vec::new()) };
}

fn kernel() -> Kernel {
    #[cfg(test)]
    return KERNEL.get();
    #[cfg(not(test))]
    glue_damping
}

extern "C" fn read_guest(addr: u64, len: u64) -> *const c_void {
    write_guest(addr, len).cast_const()
}

extern "C" fn write_guest(addr: u64, len: u64) -> *mut c_void {
    host(addr, len).map_or(null_mut(), <*mut u8>::cast)
}

#[derive(Clone, Copy)]
struct CopyRange {
    addr: u64,
    len: u64,
    ptr: *mut u8,
}

extern "C" fn write_copy(addr: u64, len: u64) -> *mut c_void {
    let Some(copy) = COPY.get() else { return null_mut() };
    let Some(offset) = addr.checked_sub(copy.addr) else { return null_mut() };
    if offset > copy.len || len > copy.len - offset {
        return null_mut();
    }
    copy.ptr.wrapping_add(offset as usize).cast()
}

impl Call {
    fn read(cx: &mut SiteCx<'_, '_>) -> Result<Self, Decline> {
        let guest = cx.guest();
        // SAFETY: this is the current thread's context for the duration of the site callback.
        let fpcr = unsafe { (*guest.as_raw()).fpcr };
        if fpcr & FPCR_NOT_PLAIN != 0 {
            return Err(Decline::FloatControl);
        }
        if guest.vreg_u64(ONE) as u32 != UNIT_BITS {
            return Err(Decline::UnitValue);
        }
        let count = guest.w(COUNT);
        if !(1..=i32::MAX as u32).contains(&count) {
            return Err(Decline::Count);
        }
        let stack = guest.sp();
        let settings = guest.x(SETTINGS);
        let velocity = guest.x(VELOCITY);
        let len = u64::from(count) * RECORD;
        let end = velocity.checked_add(len).ok_or(Decline::Range)?;
        if stack < SCRATCH_BELOW_FRAME || settings.checked_add(SETTINGS_FIRST + SETTINGS_BYTES).is_none() {
            return Err(Decline::Range);
        }
        let (image, image_end) = host_sys::info::image_span();
        if image < image_end && velocity < image_end && image < end {
            return Err(Decline::Image);
        }
        let frame = span(stack, FRAME_VALUES).ok_or(Decline::Range)?;
        Ok(Self {
            velocity,
            weight: guest.x(WEIGHT),
            position: guest.x(POSITION),
            previous: guest.x(PREVIOUS),
            settings,
            stack,
            count,
            blend: u32::from(guest.w(BLEND_MODE) == BLEND),
            anchor: [guest.vreg_u64(ANCHOR_X) as u32, frame.ld32(ANCHOR_Y), frame.ld32(ANCHOR_Z)],
            inv_step: frame.ld32(INV_STEP),
            neg_strength: frame.ld32(NEG_STRENGTH),
            radius_floor: frame.ld32(RADIUS_FLOOR),
            power_a: guest.vreg_u64(POWER_A) as u32,
            power_b: guest.vreg_u64(POWER_B) as u32,
            flush_to_zero: ((fpcr >> 24) & 1) as u32,
            read: read_guest,
            write: write_guest,
        })
    }

    fn run(&self) -> Result<u32, Decline> {
        let mut processed = 0;
        // SAFETY: the ABI is the kit's C header. It uses the range callbacks before accessing guest memory.
        let answer = unsafe { kernel()(self, &raw mut processed) };
        match answer {
            DONE if (1..=self.count).contains(&processed) => Ok(processed),
            RANGE => Err(Decline::Range),
            ALIAS => Err(Decline::Alias),
            BAD_COUNT => Err(Decline::Count),
            NARROW => Err(Decline::Narrow),
            _ => Err(Decline::Kernel),
        }
    }

    fn continuation(&self, processed: u32) -> ([u64; 4], u32, [u64; 2]) {
        let previous = processed - 1;
        let advance = u64::from(previous) * RECORD;
        let pointers = [self.velocity, self.weight, self.position, self.previous].map(|a| a + advance);
        (pointers, self.count - previous, [u64::from(self.anchor[0]), 0])
    }
}

pub(crate) fn on_loop(cx: &mut SiteCx<'_, '_>) -> i32 {
    match mode_at_call() {
        Mode::Off => return 0,
        Mode::On if !native_enabled() => return 0,
        Mode::Check => {
            if let Err(why) = predict(cx) {
                stats::call(PIECE, Err(why), false, false);
            }
            return 0;
        }
        Mode::On => {}
    }
    let answer = Call::read(cx).and_then(|call| call.run().map(|processed| (call, processed)));
    match answer {
        Ok((call, processed)) => {
            let (pointers, count, anchor) = call.continuation(processed);
            let guest = cx.guest();
            for (register, address) in STEP_POINTERS.into_iter().zip(pointers) {
                guest.set_x(register, address);
            }
            guest.set_w(COUNT, count);
            guest.set_vreg(RESTORED_ANCHOR_X, anchor);
            // The prefix contains every possible store. A skipped particle may share a dirty page with its neighbors.
            mark(call.velocity, u64::from(processed) * RECORD);
            stats::damping_answer(processed, false);
            stats::call(PIECE, Ok(()), false, false);
            1
        }
        Err(why) => {
            stats::call(PIECE, Err(why), false, false);
            0
        }
    }
}

#[derive(PartialEq, Eq)]
struct FrameKey {
    context: usize,
    stack: u64,
    frame: u64,
}

impl FrameKey {
    fn new(cx: &mut SiteCx<'_, '_>) -> Self {
        Self { context: ctx(cx) as usize, stack: cx.guest().sp(), frame: cx.guest().x(FRAME_POINTER) }
    }
}

struct Invocation {
    key: FrameKey,
    start: u64,
    count: u32,
    last_count: u32,
    frame: Option<[u8; FRAME]>,
    velocity: Vec<u8>,
    predictions: Vec<Prediction>,
}

struct Prediction {
    written: core::ops::Range<usize>,
    step: Regs,
    compared_step: bool,
    step_diff: Option<String>,
}

fn copy_velocity(addr: u64, len: usize) -> Result<Vec<u8>, Decline> {
    host(addr, len as u64).ok_or(Decline::Range)?;
    let mut bytes = Vec::new();
    // Grow the copy incrementally while probing, so a short readable prefix uses a short buffer.
    for start in (0..len).step_by(COPY_CHUNK_BYTES) {
        let end = len.min(start + COPY_CHUNK_BYTES);
        bytes.try_reserve(end - start).map_err(|_| Decline::CheckUnavailable)?;
        bytes.resize(end, 0);
        if !host_sys::mem::copy_out(addr + start as u64, &mut bytes[start..end]) {
            return Err(Decline::CheckUnavailable);
        }
    }
    Ok(bytes)
}

#[cold]
fn predict(cx: &mut SiteCx<'_, '_>) -> Result<(), Decline> {
    let key = FrameKey::new(cx);
    let count = cx.guest().w(COUNT);
    let velocity = cx.guest().x(VELOCITY);
    let covered = CHECKS.with_borrow_mut(|checks| {
        let Some(index) = checks.iter().position(|run| run.key.context == key.context) else { return false };
        let run = &mut checks[index];
        let same_progression =
            run.count.checked_sub(count).and_then(|done| run.start.checked_add(u64::from(done) * RECORD))
                == Some(velocity);
        if run.key != key || count >= run.last_count || !same_progression {
            // This frame returned without the exit observer, or the old invocation was interrupted.
            checks.swap_remove(index);
            return false;
        }
        run.last_count = count;
        run.predictions.last().is_some_and(|p| !p.compared_step && count >= p.step.w(COUNT))
    });
    if covered {
        stats::damping_covered();
        return Ok(());
    }
    let mut call = Call::read(cx)?;
    let entry = Regs::of(cx);
    call.write = write_copy;
    let processed = CHECKS.with_borrow_mut(|checks| {
        let index = match checks.iter().position(|run| run.key == key) {
            Some(index) => index,
            None => {
                let len = (u64::from(call.count) * RECORD) as usize;
                let copy = copy_velocity(velocity, len)?;
                checks.push(Invocation {
                    key,
                    start: velocity,
                    count,
                    last_count: count,
                    frame: None,
                    velocity: copy,
                    predictions: Vec::new(),
                });
                checks.len() - 1
            }
        };
        checks[index].predict(&call, entry)
    })?;
    stats::damping_answer(processed, true);
    stats::call(PIECE, Ok(()), false, false);
    Ok(())
}

impl Invocation {
    fn predict(&mut self, call: &Call, mut step: Regs) -> Result<u32, Decline> {
        let mut frame = [0; FRAME];
        if self.frame.is_none() && !host_sys::mem::copy_out(self.key.stack, &mut frame) {
            return Err(Decline::CheckUnavailable);
        }
        // Each prediction starts beyond earlier ones. The lift writes the earlier records and
        // reads the untouched tail, so the first snapshot supplies the rest of every later call.
        let offset = (call.velocity - self.start) as usize;
        let tail = &mut self.velocity[offset..];
        COPY.set(Some(CopyRange { addr: call.velocity, len: tail.len() as u64, ptr: tail.as_mut_ptr() }));
        let answer = call.run();
        COPY.set(None);
        let processed = answer?;
        self.frame.get_or_insert(frame);

        let (pointers, count_at_step, anchor) = call.continuation(processed);
        for (reg, val) in STEP_POINTERS.into_iter().zip(pointers) {
            step.x[reg] = val;
        }
        step.x[COUNT] = u64::from(count_at_step);
        step.v[RESTORED_ANCHOR_X] = anchor;
        let written = offset..offset + (u64::from(processed) * RECORD) as usize;
        self.predictions.push(Prediction { written, step, compared_step: false, step_diff: None });
        Ok(processed)
    }
}

pub(crate) fn on_step(cx: &mut SiteCx<'_, '_>) -> i32 {
    let key = FrameKey::new(cx);
    let count = cx.guest().w(COUNT);
    CHECKS.with_borrow_mut(|checks| {
        let Some(run) = checks.iter_mut().find(|run| run.key.context == key.context) else { return };
        let Some(prediction) = run.predictions.last_mut() else { return };
        if prediction.compared_step || count != prediction.step.w(COUNT) {
            return;
        }
        let got = Regs::of(cx);
        let want = &prediction.step;
        let mut diff = kept_diff(want, &got, FRAME_REGS, 1 << RESTORED_ANCHOR_X);
        for (reg, name) in [(TIME_EXPONENT, "time exponent"), (ONE, "unit value")] {
            if (want.v[reg][0] as u32) != (got.v[reg][0] as u32) && diff.is_none() {
                diff = Some(format!("{name} changed before the step"));
            }
        }
        prediction.compared_step = true;
        prediction.step_diff = diff;
    });
    0
}

fn byte_diff(expect: &[u8], actual: &[u8], region: &str) -> Option<String> {
    let offset = expect.iter().zip(actual).position(|(a, b)| a != b)?;
    Some(format!("{region} byte {offset}: host {:02x} lifted {:02x}", expect[offset], actual[offset]))
}

fn log_mismatch(info: &str) {
    if !REPORTED.swap(true, Relaxed) {
        host_sys::log::info(&format!("glue: damping check mismatch: {info}"));
    }
}

#[cfg(test)]
pub(crate) fn reset_report() {
    REPORTED.store(false, Relaxed);
}

pub(crate) fn on_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let key = FrameKey::new(cx);
    let run = CHECKS.with_borrow_mut(|checks| {
        let index = checks.iter().position(|run| run.key.context == key.context)?;
        Some(checks.swap_remove(index))
    });
    let Some(run) = run else { return 0 };
    let Some(want_frame) = run.frame else { return 0 };
    let mut frame = [0; FRAME];
    if !host_sys::mem::copy_out(run.key.stack, &mut frame) {
        return 0;
    }
    let frame_diff = byte_diff(&want_frame, &frame, "stack frame");
    let got = Regs::of(cx);
    let exit_diff =
        run.predictions.first().and_then(|prediction| kept_diff(&prediction.step, &got, (0xf << 26) | (1 << STACK), 0));
    if let Some(info) = frame_diff.or(exit_diff) {
        log_mismatch(&info);
        stats::damping_frame_mismatch();
    }
    for prediction in run.predictions {
        if !prediction.compared_step {
            continue;
        }
        let addr = run.start + prediction.written.start as u64;
        let Ok(actual) = copy_velocity(addr, prediction.written.len()) else { continue };
        let bytes = byte_diff(&run.velocity[prediction.written], &actual, "velocity");
        let diff = prediction.step_diff.or(bytes);
        if let Some(ref info) = diff {
            log_mismatch(info);
        }
        stats::damping_compared(diff.is_some());
    }
    0
}
