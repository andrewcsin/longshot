//! The skinning matrix palette's two loops in `f_81500200` (`kernels/anim_palette.c`), hooked just after the call that
//! gives the palette's buffer (a `jump` site to the loops' way out).
//!
//! At the site the routine has the model object in x19, the model's index in w20 and the palette's buffer, the call's
//! result, in x0. The kernel reads the object's resource and bones and computes every matrix of the palette (the
//! smooth-skinned ones, a bone's world matrix times its inverse bind matrix, then the rigid ones, a bone's world
//! matrix as three rows), 48 bytes each, into the thread's buffer; the hook stores them at the palette's buffer and
//! marks them. After the loops `f_81500200` reads one register they leave: x10, the model's index sign-extended (every
//! way through the loops sets it, from w20 alone), which the hook sets; every other register the loops write is
//! written again before it is read, or reaches no reader (the call after the loops and the routine's callers write
//! them first). So the hook stores the palette, sets x10 and answers non-zero: the lifted code goes on at the way out.
//!
//! Unwired since #2235 (slower than `main`'s lift in the production-hook timing): neither site is in the table and no
//! callback is installed; the tests run these hooks directly.
//!
//! Check mode: the answer waits ([`PENDING`]), the lifted loops run, and at the way out (`animation.paletteEnd`, a
//! `before` site, check mode's only) everything the rest of the routine reads is compared with it: the
//! palette's bytes (the region from the object's matrix counts, at the call's buffer), x10, the callee-saved registers
//! that pass through the loops unchanged (x19-x29, SP, the low halves of v8-v15), FPCR and FPSR. An answer whose way out never comes (a
//! second entry first), or that has no way out to wait for (the build places no `animation.paletteEnd`), is counted as
//! not compared.

use core::cell::RefCell;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::kept_diff;
use native_hook::mem::mark;

use crate::ffi;
use crate::layout::{
    INDEX_X, LIVE_THROUGH_X, OBJ_RESOURCE, OBJ_X, PALETTE_CODE, PALETTE_MATRIX, PALETTE_MAX, PALETTE_OUT_X, RES_RIGID,
    RES_SMOOTH, WAY_OUT_X,
};
use crate::stats::{self, Piece, Reason, S};
use crate::whole::peek;
use crate::{Mode, ab_off, gate_open};

/// What check mode compares at the way out of the integer registers: x10, the callee-saved ones (x19-x28, the frame
/// x29: the rest of the routine reads x19 and x29 and restores the others, which must reach its caller as they came)
/// and SP. With them the low halves of v8-v15 (callee-saved; their upper halves are the caller's to lose).
const KEPT_X: u32 = 1 << WAY_OUT_X | 0x3ff << 19 | 1 << LIVE_THROUGH_X[1] | 1 << LIVE_THROUGH_X[2];

/// The first low half of v8-v15 the lifted loops left otherwise, in words.
fn low_v_diff(want: &Regs, got: &Regs) -> Option<String> {
    (8..16)
        .find(|&r| want.v[r][0] != got.v[r][0])
        .map(|r| format!("the low half of v{r} host {:016x} lifted {:016x}", want.v[r][0], got.v[r][0]))
}

/// The palette's kernel: the object, the buffer, the thread's matrices, their room, their bytes; 1 done.
pub(crate) type Kernel = fn(u64, u64, *mut u8, usize, &mut u32) -> core::ffi::c_int;

/// The palette site is inside the routine, after its prologue. No whole-function
/// frame is pending, so each kernel load needs only the guest-window check.
extern "C" fn palette_range(a: u64, n: u64) -> *mut core::ffi::c_void {
    native_hook::mem::host(a, n).map_or(core::ptr::null_mut(), <*mut u8>::cast)
}

/// `kernels/anim_palette.c`'s.
pub(crate) fn real_kernel(obj: u64, out: u64, scratch: *mut u8, room: usize, bytes: &mut u32) -> core::ffi::c_int {
    // SAFETY: the kernel reads guest memory only through the resolver; it writes `room` bytes of `scratch` at most,
    // and `bytes`.
    unsafe { ffi::anim_skin_palette(palette_range, obj, out, scratch, room, bytes) }
}

#[cfg(test)]
thread_local! {
    pub(crate) static KERNEL: core::cell::Cell<Kernel> = const { core::cell::Cell::new(real_kernel) };
}

fn kernel() -> Kernel {
    #[cfg(test)]
    {
        KERNEL.get()
    }
    #[cfg(not(test))]
    {
        real_kernel
    }
}

/// Check mode's answer, waiting for the way out: the registers as the hook would leave them, and the palette's bytes
/// as it would leave them (its region from the inputs, with the answer laid over its bytes at the site).
pub(crate) struct Want {
    regs: Regs,
    at: u64,
    bytes: Vec<u8>,
}

thread_local! {
    /// The thread's matrices (1,024 of 48 bytes; a larger palette runs lifted).
    static SCRATCH: RefCell<Box<[u8]>> = RefCell::new(vec![0; PALETTE_MAX * PALETTE_MATRIX].into());
    /// Check mode: the answer waiting at the loops' way out.
    pub(crate) static PENDING: RefCell<Option<Box<Want>>> = const { RefCell::new(None) };
}

/// x10 as every way through the loops leaves it: the model's index (w20), sign-extended.
fn way_out_x10(x: &[u64; 32]) -> u64 {
    i64::from(x[INDEX_X] as u32 as i32) as u64
}

/// The palette's region from the call's inputs: the buffer, 48 bytes times the object's smooth and rigid matrix counts.
/// `None` when the counts cannot be read (the loops would not get past them either).
fn region(x: &[u64; 32]) -> Option<(u64, usize)> {
    let res = peek::<8>(x[OBJ_X].wrapping_add(OBJ_RESOURCE)).map(u64::from_le_bytes)?;
    let smooth = peek::<2>(res.wrapping_add(RES_SMOOTH)).map(u16::from_le_bytes)?;
    let rigid = peek::<2>(res.wrapping_add(RES_RIGID)).map(u16::from_le_bytes)?;
    Some((x[PALETTE_OUT_X], PALETTE_MATRIX * (usize::from(smooth) + usize::from(rigid))))
}

/// The kernel on the registers of `c`, its matrices in `scratch`: their bytes, or why the loops run lifted (first: the
/// routine's code not the game's own).
fn answer(c: &Ctx, scratch: &mut [u8]) -> Result<(*mut u8, usize), Reason> {
    if !PALETTE_CODE.is_stock() {
        return Err(Reason::Patched);
    }
    if !gate_open(c.fpcr) {
        return Err(Reason::Gate);
    }
    let (obj, out) = (c.x[OBJ_X], c.x[PALETTE_OUT_X]);
    let mut bytes = 0u32;
    let (at, room) = (scratch.as_mut_ptr(), scratch.len());
    // (at the float control its proof had: native_hook::fp)
    if native_hook::fp::at_default(|| kernel()(obj, out, at, room, &mut bytes)) == 0 {
        return Err(Reason::Kernel(0));
    }
    let n = bytes as usize;
    if n > scratch.len() {
        return Err(Reason::Kernel(1));
    }
    let dest = if n == 0 {
        core::ptr::null_mut()
    } else {
        let p = crate::store(out, n as u64);
        if p.is_null() {
            return Err(Reason::Output);
        }
        p.cast()
    };
    Ok((dest, n))
}

/// `animation.palette` (a jump to the loops' way out: non-zero, the loops done; unwired: no site).
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_palette(cx: &mut SiteCx<'_, '_>) -> i32 {
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    let k = Piece::Palette;
    if mode == Mode::Check {
        stats::count(k, S::Calls, 1);
        check(c);
        // (the lifted loops run; their way out compares)
        return 0;
    }
    if ab_off() {
        return stats::plain_done(k, Err(Reason::Ab));
    }
    let done = SCRATCH.with_borrow_mut(|s| {
        // SAFETY: the running hook's context; read while nothing writes it.
        let c = unsafe { &mut *c };
        let (p, n) = answer(c, s)?;
        if n != 0 {
            // SAFETY: `p` holds the n guest bytes at the buffer (accepted by store above); `s` the kernel's.
            unsafe { core::ptr::copy_nonoverlapping(s.as_ptr(), p, n) };
            mark(c.x[PALETTE_OUT_X], n as u64);
        }
        c.x[WAY_OUT_X] = way_out_x10(&c.x);
        Ok(())
    });
    stats::plain_done(k, done)
}

/// Check mode at the site: the kernel's answer and the palette's expected bytes, waiting for the way out.
fn check(c: *mut Ctx) {
    let k = Piece::Palette;
    if PENDING.take().is_some() {
        // (an answer left by loops that did not reach their way out: not compared)
        stats::count(k, S::Pending, -1);
        stats::count(k, S::Unchecked, 1);
    }
    let want = SCRATCH.with_borrow_mut(|s| {
        // SAFETY: the running hook's context; read while nothing writes it.
        let cr = unsafe { &*c };
        let (_, n) = answer(cr, s)?;
        // SAFETY: as above.
        let mut regs = unsafe { Regs::load(c) };
        regs.x[WAY_OUT_X] = way_out_x10(&cr.x);
        // the region from the inputs, its bytes now, the answer laid over them (a region not readable: not compared)
        let (at, len) = region(&cr.x).unwrap_or((cr.x[PALETTE_OUT_X], n));
        let mut bytes = vec![0u8; len.max(n)];
        let read = host_sys::mem::copy_out(at, &mut bytes);
        bytes[..n].copy_from_slice(&s[..n]);
        Ok::<_, Reason>(read.then(|| Box::new(Want { regs, at, bytes })))
    });
    match want {
        Ok(w) => {
            stats::count(k, S::Native, 1);
            match w {
                Some(w) if crate::END_MISSING.load(core::sync::atomic::Ordering::Relaxed) == 0 => {
                    stats::count(k, S::Pending, 1);
                    PENDING.set(Some(w));
                    // (published now: the call is whole, its answer waiting; the way out counts its compare)
                    stats::commit();
                }
                _ => {
                    // (no way out placed to compare at, or the palette not readable)
                    stats::count(k, S::Unchecked, 1);
                    stats::call_done();
                }
            }
        }
        Err(r) => {
            stats::lifted(k, r);
            stats::call_done();
        }
    }
}

/// `animation.paletteEnd` (check mode only): the waiting answer against the lifted loops' palette, x10, x19, x29, SP,
/// FPCR and FPSR. (Unwired with the palette: no site.)
#[cfg_attr(not(test), allow(dead_code, reason = "measured slower than the lift; kept for offline checks"))]
pub(crate) fn on_palette_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(want) = PENDING.take() else { return 0 };
    let got = Regs::of(cx);
    let k = Piece::Palette;
    stats::count(k, S::Pending, -1);
    stats::count(k, S::Checked, 1);
    let w = &want.regs;
    let fpcr = || (w.fpcr != got.fpcr).then(|| format!("FPCR host {:#x} lifted {:#x}", w.fpcr, got.fpcr));
    let memory = || {
        let mut now = vec![0u8; want.bytes.len()];
        if !host_sys::mem::copy_out(want.at, &mut now) {
            return Some("the palette: unreadable after the lifted loops".to_string());
        }
        (0..now.len()).find(|&i| now[i] != want.bytes[i]).map(|i| {
            format!(
                "the palette, matrix {} byte {}: host {:02x} lifted {:02x}",
                i / PALETTE_MATRIX,
                i % PALETTE_MATRIX,
                want.bytes[i],
                now[i]
            )
        })
    };
    if let Some(what) = memory().or_else(|| kept_diff(w, &got, KEPT_X, 0)).or_else(|| low_v_diff(w, &got)).or_else(fpcr)
    {
        stats::mismatch(k, &what);
    }
    stats::call_done();
    0
}
