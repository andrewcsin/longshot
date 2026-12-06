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
    BOX_ARG, BOX_BYTES, BOX_TEST, BOX_WORD, CARRIED_VECTORS, CORNER_BYTES, FIRST_PLANE, FIRST_PLANE_END, MAX_PLANES,
    PLANE_COUNT, PLANE_STRIDE, VISIBLE_RESULT, VOLUME_ARG, VOLUME_BYTES,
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
    let fz = ((fpcr >> 24) & 1) as c_int;

    // Each guest read is one the routine itself makes for this input (the kit's SPEC.md, sections 2 and 3; audited: 0
    // bytes the routine does not read, beyond the page-level rule in native-hook's README), made once
    // the routine is sure to make it: the box word; when it is set, `Vmin` and `Bmax`, then `Vmax` and `Bmin` unless
    // those two cull; the count once the volume's box keeps the model's; the model's box when there are planes; each
    // plane once every plane before it has kept the box. Bytes not read yet stay zeros in the local copies.
    let mut volume = [0; VOLUME_BYTES as usize];
    let mut bounds = [0; BOX_BYTES as usize];
    let word = volume_addr.checked_add(BOX_WORD as u64).ok_or(Reason::Volume)?;
    if !mem::hook_read(word, &mut volume[BOX_WORD..BOX_WORD + 4]) {
        return Err(Reason::Volume);
    }
    let tests_box = volume[BOX_WORD..BOX_WORD + 4] != [0; 4];
    if tests_box {
        // Step 1, `Vmin` against `Bmax`, with no plane: `Vmax` and `Bmin` are zeros, and 0 > 0 on every lane keeps the
        // box in step 2, so the kernel's answer is step 1's.
        let bmax = box_addr.checked_add(CORNER_BYTES as u64).ok_or(Reason::Box)?;
        if !mem::hook_read(volume_addr, &mut volume[..CORNER_BYTES]) {
            return Err(Reason::Volume);
        }
        if !mem::hook_read(bmax, &mut bounds[CORNER_BYTES..]) {
            return Err(Reason::Box);
        }
        if run_box(&volume, &bounds, fz)? == 0 {
            return Ok(0);
        }
        // Step 2, with all four corners.
        let vmax = volume_addr.checked_add(CORNER_BYTES as u64).ok_or(Reason::Volume)?;
        if !mem::hook_read(vmax, &mut volume[CORNER_BYTES..2 * CORNER_BYTES]) {
            return Err(Reason::Volume);
        }
        if !mem::hook_read(box_addr, &mut bounds[..CORNER_BYTES]) {
            return Err(Reason::Box);
        }
        if run_box(&volume, &bounds, fz)? == 0 {
            return Ok(0);
        }
    }

    // (no overflow: the box word's address is 4 bytes past the count's)
    if !mem::hook_read(volume_addr + PLANE_COUNT as u64, &mut volume[PLANE_COUNT..PLANE_COUNT + 4]) {
        return Err(Reason::Volume);
    }
    let count = i32::from_le_bytes(volume[PLANE_COUNT..PLANE_COUNT + 4].try_into().unwrap());
    if count < 1 {
        return Ok(1);
    }
    if !tests_box && !mem::hook_read(box_addr, &mut bounds) {
        return Err(Reason::Box);
    }

    // Then the planes in order, each as the kernel's only plane with the box word clear. A plane keeps or culls the box
    // whatever the other planes hold, and the routine stops at the first plane that culls it.
    volume[BOX_WORD..BOX_WORD + 4].fill(0);
    set_count(&mut volume, 1);
    for plane in 0..u64::try_from(count).unwrap_or(0) {
        if plane == MAX_PLANES {
            return Err(Reason::Plane);
        }
        // (no overflow: the window holds the count's address, and the planes up to the limit are a few KiB past it)
        let at = volume_addr + FIRST_PLANE + plane * PLANE_STRIDE;
        if !mem::hook_read(at, &mut volume[FIRST_PLANE as usize..FIRST_PLANE_END as usize]) {
            return Err(Reason::Plane);
        }
        if run_box(&volume, &bounds, fz)? == 0 {
            return Ok(0);
        }
    }
    Ok(1)
}

fn set_count(volume: &mut [u8; VOLUME_BYTES as usize], count: i32) {
    volume[PLANE_COUNT..PLANE_COUNT + 4].copy_from_slice(&count.to_le_bytes());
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
