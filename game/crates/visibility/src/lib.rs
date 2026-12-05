//! `HOS_NATIVE_VISIBILITY` runs the read-only box-against-view test on a host kernel.
#![allow(unsafe_code)]

mod layout;
mod stats;

use core::cell::Cell;
use core::ffi::c_int;
use core::sync::atomic::{AtomicU8, Ordering::Relaxed};

use game_sites::{SiteCx, SiteFn};
use native_hook::{Mode, Regs, check, mem, regs};

use crate::layout::{
    BOX_ARG, BOX_BYTES, BOX_TEST, FIRST_PLANE_END, INLINE_PLANES, PLANE_COUNT, PLANE_STRIDE, VISIBLE_RESULT,
    VOLUME_ARG, VOLUME_BYTES,
};
use crate::stats::{Outcome, Reason};

const SWITCH: &str = "HOS_NATIVE_VISIBILITY";
const SITE: &str = "visibility.boxTest";
const UNREAD: u8 = 0xff;
const UNLOGGED: u8 = 0x80;
const UNDERFLOW: u32 = 1 << 3;
static MODE: AtomicU8 = AtomicU8::new(UNREAD);

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}

#[repr(C)]
#[derive(Default)]
struct BoxResult {
    visible: u32,
    fpsr: u32,
    why: c_int,
}

type Kernel = unsafe extern "C" fn(*const u8, u64, *const u8, c_int, *mut BoxResult) -> c_int;

unsafe extern "C" {
    fn vis_box_80029240(volume: *const u8, volume_n: u64, bounds: *const u8, fz: c_int, res: *mut BoxResult) -> c_int;
}

#[cfg(test)]
thread_local! {
    static TEST_KERNEL: Cell<Kernel> = const { Cell::new(vis_box_80029240) };
}

fn mode_bits() -> u8 {
    let bits = MODE.load(Relaxed);
    if bits != UNREAD {
        return bits;
    }
    let read = native_hook::read_mode(SWITCH) as u8 | UNLOGGED;
    match MODE.compare_exchange(UNREAD, read, Relaxed, Relaxed) {
        Ok(_) => read,
        Err(current) => current,
    }
}

fn mode_of(bits: u8) -> Mode {
    match bits & !UNLOGGED {
        0 => Mode::Off,
        1 => Mode::On,
        _ => Mode::Check,
    }
}

/// The visibility entry callback, installed when the startup switch is on or in check mode.
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    match mode_of(mode_bits()) {
        Mode::Off => Vec::new(),
        Mode::On | Mode::Check => vec![(SITE, on_box_test)],
    }
}

/// Report the last counts and decline reasons at shutdown.
pub fn end() {
    let mode = mode_of(mode_bits());
    if mode != Mode::Off {
        stats::end(mode);
    }
}

fn on_box_test(cx: &mut SiteCx<'_, '_>) -> i32 {
    let bits = mode_bits();
    let mode = mode_of(bits);
    match mode {
        Mode::Off => return 0,
        Mode::On if host_sys::paths::ab_value(c"HOS_NATIVE_VISIBILITY", 1) == 0 => return 0,
        Mode::Check if INSIDE.get() => return 0,
        _ => {}
    }
    if bits & UNLOGGED != 0 && MODE.compare_exchange(bits, bits & !UNLOGGED, Relaxed, Relaxed).is_ok() {
        host_sys::log::info(match mode {
            Mode::Check => "visibility: HOS_NATIVE_VISIBILITY=check compares the box-against-view test with the lift",
            _ => "visibility: box-against-view test on the host (HOS_NATIVE_VISIBILITY, on by default)",
        });
    }

    let outcome = match answer(cx) {
        Err(reason) => Outcome::Declined(reason),
        Ok(visible) if mode == Mode::Check => compare(cx, visible),
        Ok(visible) => {
            cx.guest().set_w(VISIBLE_RESULT, visible);
            Outcome::Native
        }
    };
    stats::count(mode, outcome);
    i32::from(!matches!(outcome, Outcome::Declined(_) | Outcome::Unchecked))
}

fn answer(cx: &mut SiteCx<'_, '_>) -> Result<u32, Reason> {
    // SAFETY: the helper gives us this hook's context; only the running guest thread uses its FPCR.
    let fpcr = unsafe { (*regs::ctx(cx)).fpcr };
    if fpcr & regs::FPCR_NOT_PLAIN != 0 {
        return Err(Reason::Fpcr);
    }
    if !host_float_mode() {
        return Err(Reason::HostFloat);
    }

    let guest = cx.guest();
    let volume_addr = guest.x(VOLUME_ARG);
    let mut volume = mem::span(volume_addr, VOLUME_BYTES).ok_or(Reason::Volume)?;
    let bounds = mem::host(guest.x(BOX_ARG), BOX_BYTES).ok_or(Reason::Box)?;
    let count = volume.ld32(PLANE_COUNT) as i32;
    let mut volume_n = VOLUME_BYTES;
    if count > INLINE_PLANES {
        let extended = FIRST_PLANE_END + (count as u64 - 1) * PLANE_STRIDE;
        // The kernel can still answer from the checked prefix if an early plane culls the box.
        if let Some(span) = mem::span(volume_addr, extended) {
            volume = span;
            volume_n = extended;
        }
    }

    let mut result = BoxResult::default();
    #[cfg(not(test))]
    let run: Kernel = vis_box_80029240;
    #[cfg(test)]
    let run = TEST_KERNEL.get();
    let fz = ((fpcr >> 24) & 1) as c_int;
    // SAFETY: both read ranges were resolved through the host, and result is a writable C-layout local.
    // The C ABI takes no FPSR input. For the lift, treating every cumulative flag (0x9f) as already set means
    // discarding the reported status and leaving the guest's actual FPSR as it was.
    let done = unsafe { run(volume.ptr(), volume_n, bounds, fz, &mut result) };
    if done == 0 {
        return Err(match result.why {
            1 => Reason::KernelRange,
            2 => Reason::KernelValue,
            3 => Reason::KernelOther,
            _ => Reason::Unknown,
        });
    }
    // The Arm flushes tiny results before rounding. The lift can keep a result that rounds up to the
    // minimum normal. A reported underflow with FZ on leaves that possibility open, so run the lift.
    if fz != 0 && result.fpsr & UNDERFLOW != 0 {
        return Err(Reason::FlushUnderflow);
    }
    Ok(result.visible)
}

fn host_float_mode() -> bool {
    #[cfg(target_arch = "x86_64")]
    {
        let mut mxcsr = 0_u32;
        // SAFETY: stmxcsr writes exactly four bytes to this local and leaves the host float environment as it was.
        unsafe { core::arch::asm!("stmxcsr [{ptr}]", ptr = in(reg) &raw mut mxcsr, options(nostack, preserves_flags)) };
        // Round to nearest, FTZ and DAZ off, exceptions masked. Sticky status can have any value.
        mxcsr & 0xffc0 == 0x1f80
    }
    #[cfg(not(target_arch = "x86_64"))]
    true
}

fn compare(cx: &mut SiteCx<'_, '_>, visible: u32) -> Outcome {
    let before = Regs::of(cx);
    let raw = regs::ctx(cx);
    INSIDE.set(true);
    // SAFETY: this is the running hook's context, and no guest-register borrow is live during the nested call.
    let ran = unsafe { host_sys::call::run_on(raw, BOX_TEST) };
    INSIDE.set(false);
    if !ran {
        return Outcome::Unchecked;
    }

    // Neither routine writes guest memory. Only the return and the preserved state can differ.
    let lifted = Regs::of(cx);
    let result_diff = lifted.x[VISIBLE_RESULT] != u64::from(visible);
    if result_diff {
        host_sys::log::info(&format!(
            "visibility: box test MISMATCH (return): host {visible}, lifted {}",
            lifted.x[VISIBLE_RESULT]
        ));
    }
    let preserved_diff = check::seen_diff(&before, &lifted, 0).is_some();
    if preserved_diff {
        log_preserved_differences(before, lifted);
    }
    Outcome::Compared { mismatch: result_diff || preserved_diff }
}

fn log_preserved_differences(before: Regs, mut lifted: Regs) {
    if let Some(detail) = check::fpsr_diff(&before, &lifted) {
        host_sys::log::info(&format!("visibility: box test MISMATCH: {detail}"));
        lifted.fpsr = before.fpsr;
    }
    for reg in (19..=29).chain([31]) {
        if let Some(detail) = check::kept_diff(&before, &lifted, 1 << reg, 0) {
            host_sys::log::info(&format!("visibility: box test MISMATCH: {detail}"));
        }
    }
    for reg in 8..16 {
        lifted.v[reg][1] = before.v[reg][1];
        if let Some(detail) = check::kept_diff(&before, &lifted, 0, 1 << reg) {
            host_sys::log::info(&format!("visibility: box test MISMATCH: {detail}"));
        }
    }
}

#[cfg(test)]
mod tests;
