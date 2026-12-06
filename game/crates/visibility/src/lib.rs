//! The read-only box-against-view kernel and its unwired hook for offline checks.
#![allow(unsafe_code)]

mod layout;
mod stats;

use core::cell::Cell;
use core::ffi::c_int;

use game_sites::{SiteCx, SiteFn};
use guest::NULL_PAGE_END;
use native_hook::{Regs, check, mem, regs};

pub use native_hook::Mode;

use crate::layout::{
    BOX_ARG, BOX_BYTES, BOX_TEST, CARRIED_VECTORS, FIRST_PLANE_END, INLINE_PLANES, PLANE_COUNT, PLANE_STRIDE,
    VISIBLE_RESULT, VOLUME_ARG, VOLUME_BYTES,
};
use crate::stats::{Outcome, Reason};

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

/// The visibility entry callback for a harness that places the box test site.
#[must_use]
pub fn box_test_callback(mode: Mode) -> Option<SiteFn> {
    match mode {
        Mode::Off => None,
        Mode::On => Some(on_box_test),
        Mode::Check => Some(check_box_test),
    }
}

/// Report the last counts and decline reasons at shutdown.
pub fn end(mode: Mode) {
    if mode != Mode::Off {
        stats::end(mode);
    }
}

fn on_box_test(cx: &mut SiteCx<'_, '_>) -> i32 {
    let outcome = match answer(cx) {
        Err(reason) => Outcome::Declined(reason),
        Ok(visible) => {
            cx.guest().set_w(VISIBLE_RESULT, visible);
            Outcome::Native
        }
    };
    stats::count(Mode::On, outcome);
    i32::from(matches!(outcome, Outcome::Native))
}

fn check_box_test(cx: &mut SiteCx<'_, '_>) -> i32 {
    if INSIDE.get() {
        return 0;
    }
    let outcome = match answer(cx) {
        Ok(visible) => compare(cx, visible),
        Err(reason) => Outcome::Declined(reason),
    };
    stats::count(Mode::Check, outcome);
    i32::from(matches!(outcome, Outcome::Compared { .. }))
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
    let box_addr = guest.x(BOX_ARG);
    if volume_addr < NULL_PAGE_END {
        return Err(Reason::Volume);
    }
    // The kernel may read the box on paths the lift skips. The Windows host does not commit the null page on touch.
    if box_addr < NULL_PAGE_END {
        return Err(Reason::Box);
    }
    let mut volume = [0; VOLUME_BYTES as usize];
    let mut bounds = [0; BOX_BYTES as usize];
    if !mem::hook_read(volume_addr, &mut volume) {
        return Err(Reason::Volume);
    }
    if !mem::hook_read(box_addr, &mut bounds) {
        return Err(Reason::Box);
    }

    let fz = ((fpcr >> 24) & 1) as c_int;
    match run_box(&volume, &bounds, fz) {
        Err(Reason::KernelRange) => extend_volume(volume_addr, &volume, &bounds, fz),
        result => result,
    }
}

fn run_box(volume: &[u8], bounds: &[u8; BOX_BYTES as usize], fz: c_int) -> Result<u32, Reason> {
    let mut result = BoxResult::default();
    #[cfg(not(test))]
    let run: Kernel = vis_box_80029240;
    #[cfg(test)]
    let run = TEST_KERNEL.get();
    // SAFETY: both inputs are readable local copies, and result is a writable C-layout local.
    // The C ABI takes no FPSR input. For the lift, treating every cumulative flag (0x9f) as already set means
    // discarding the reported status and leaving the guest's actual FPSR as it was.
    let done = unsafe { run(volume.as_ptr(), volume.len() as u64, bounds.as_ptr(), fz, &mut result) };
    if done == 0 {
        return Err(match result.why {
            1 => Reason::KernelRange,
            2 => Reason::KernelValue,
            3 => Reason::KernelOther,
            4 => Reason::KernelBoundary,
            _ => Reason::Unknown,
        });
    }
    Ok(result.visible)
}

#[cold]
fn extend_volume(
    addr: u64,
    prefix: &[u8; VOLUME_BYTES as usize],
    bounds: &[u8; BOX_BYTES as usize],
    fz: c_int,
) -> Result<u32, Reason> {
    let count = i32::from_le_bytes(prefix[PLANE_COUNT..PLANE_COUNT + 4].try_into().unwrap());
    if count <= INLINE_PLANES {
        return Err(Reason::KernelRange);
    }
    let limit = FIRST_PLANE_END + (count as u64 - 1) * PLANE_STRIDE;
    // Keep the original window rule. The kernel has already had a chance to cull within the fixed prefix.
    mem::host(addr, limit).ok_or(Reason::KernelRange)?;
    let limit = usize::try_from(limit).map_err(|_| Reason::KernelRange)?;
    let stride = PLANE_STRIDE as usize;
    let mut volume = prefix.to_vec();
    let mut next = (FIRST_PLANE_END + INLINE_PLANES as u64 * PLANE_STRIDE) as usize;
    let mut planes = 1usize;
    loop {
        let end = next + (planes - 1).min((limit - next) / stride) * stride;
        if extend_prefix(addr, &mut volume, end) {
            planes = planes.saturating_mul(2);
        } else if end > next && extend_prefix(addr, &mut volume, next) {
            // A later page can be inaccessible even when the next required plane is readable.
            planes = 1;
        } else {
            return Err(Reason::KernelRange);
        }
        match run_box(&volume, bounds, fz) {
            Err(Reason::KernelRange) if volume.len() < limit => next = volume.len() + stride,
            result => return result,
        }
    }
}

fn extend_prefix(addr: u64, volume: &mut Vec<u8>, end: usize) -> bool {
    let start = volume.len();
    if volume.try_reserve_exact(end - start).is_err() {
        return false;
    }
    volume.resize(end, 0);
    if mem::hook_read(addr + start as u64, &mut volume[start..]) {
        return true;
    }
    volume.truncate(start);
    false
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

    // The return and preserved state are the only outputs of this read-only routine.
    Outcome::Compared { mismatch: compare_answer(&before, &Regs::of(cx), visible) }
}

fn compare_answer(before: &Regs, lifted: &Regs, visible: u32) -> bool {
    let result_diff = lifted.x[VISIBLE_RESULT] != u64::from(visible);
    let preserved_diff = check::seen_diff(before, lifted, CARRIED_VECTORS);
    let mismatch = result_diff || preserved_diff.is_some();
    if mismatch && stats::first_report() {
        if result_diff {
            host_sys::log::info(&format!(
                "visibility: box test MISMATCH (return): host {visible}, lifted {}",
                lifted.x[VISIBLE_RESULT]
            ));
        } else if let Some(detail) = preserved_diff {
            host_sys::log::info(&format!("visibility: box test MISMATCH: {detail}"));
        }
    }
    mismatch
}

#[cfg(test)]
mod tests;
