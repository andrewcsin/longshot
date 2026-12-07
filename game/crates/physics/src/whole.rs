//! The whole functions' hook, shared by the pieces (each an `entry` site that can return). Each piece says what is its
//! own ([`Whole`]): how its kernel is called on the routine's arguments, what the routine returns, the ranges a done
//! call wrote, and which regions the routine may write, found from its arguments.
//!
//! First, before any guest read, whether the piece's code is the game's own ([`Whole::stock`]): where an ExeFS patch of
//! the build may write a byte of the routine or of a routine its kernel absorbs, or the host cannot tell, the call runs
//! translated, in every mode, counted as declined ("patched or unknown code").
//!
//! The plain path: the float-mode gate; for a routine with a frame, the stack it writes below the stack pointer (the
//! pointer 16-byte aligned, the frame wholly in the window and outside the game's image, or the call runs lifted);
//! every region the routine may write outside the game's loaded image ([`crate::in_image`]) or the call is declined
//! before anything is written (a kernel given [`crate::store`] for its stores refuses them there itself); then the
//! kernel, which reads what the routine reads and, done, makes the routine's stores itself (the contact set-up's
//! kernel hands them to its hook, which makes them in order); the ranges the call wrote are marked for the renderer's
//! write watch, x0 is set where the routine returns a value, a status flag the kernel reports that the lift keeps (QC)
//! is ORed into FPSR, and the hook answers non-zero: the routine returns at once. A call the kernel declines has
//! written nothing and is answered 0: the lifted routine runs.
//!
//! What a caller can see of a routine is the memory it writes, its return value and the callee-saved registers (which
//! the routine leaves as they were, as the hook does). Its scratch registers and the flags are dead at its return: no
//! caller reads one before writing it (docs/dev/reference/native-physics/README.md).
//!
//! Check mode: the regions the routine may write (from its arguments, never from what the kernel wrote) and every
//! range the kernel asks for resolve into private copies ([`crate::shadow`]): the kernel runs on them and never touches
//! guest memory. Then the lifted routine runs from the hook on memory as the call found it (its own hook answering 0
//! meanwhile), and every byte of every region is compared with the copies', then x0 where the routine returns a value,
//! the callee-saved registers and FPSR, the kernel's registers made by the plain path's own hand-back. A kernel that
//! changed a byte outside the regions, or a declined call that changed any byte, is a mismatch. A call whose regions
//! could not all be copied is not counted as compared.

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::check::seen_diff;
use native_hook::{Regs, Stock};

use crate::shadow;
use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// A region a routine may write: its guest address, its bytes, what it is (for a mismatch's words).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Region {
    pub at: u64,
    pub n: usize,
    pub what: &'static str,
}

/// What a done call changes in the guest context. The answer marks its own stores on the plain path.
#[derive(Default)]
pub(crate) struct Done {
    pub x0: Option<u64>,
    pub fpsr: u32,
}

/// A whole function's piece.
pub(crate) trait Whole {
    /// The piece, as counted and logged.
    const PIECE: Piece;
    /// The routine (run from the hook in check mode).
    const FN: u64;
    /// The stack it and the callees its kernel absorbs use below the stack pointer at entry (its frame written before
    /// its inputs are read): an input or an output there is declined by the resolvers. 0 for a leaf with no frame, or
    /// a kernel that is given the stack pointer and declines the overlap itself.
    const FRAME: u64;
    /// The frame the routine (and the callees its kernel absorbs) writes below the stack pointer, which it must be
    /// able to: the pointer 16-byte aligned, `[SP - STACK, SP)` in the window, no underflow, outside the game's image,
    /// or the call runs lifted (the routine faults where the Arm would). 0 for a leaf with no frame.
    const STACK: u64 = 0;
    /// A fixed output to check against the image before calling the kernel (register, bytes).
    /// Pieces with path-dependent outputs check their stores in their own answer or resolver.
    const OUTPUT: Option<(usize, u64)> = None;

    /// Whether the hook is running the lifted routine on this thread (its own call then runs lifted).
    fn inside() -> &'static LocalKey<Cell<bool>>;
    /// The code the piece stands in for (`layout.rs`'s `*_CODE`: the routine and the routines its kernel absorbs): the
    /// call is answered only while it is stock. `None` only for a piece that is not wired (`lib.rs`'s `UNWIRED`); a
    /// piece is wired with its code named (the tests' `every_wired_piece_runs_translated_over_patched_or_unknown_code`).
    fn stock() -> Option<&'static Stock>;
    /// The kernel on the routine's arguments (`c`: the context at entry, behind the gate): done, its stores made; or
    /// why the call runs lifted, nothing written.
    fn answer<const CHECK: bool>(c: &Ctx) -> Result<Done, Reason>;
    /// The regions the routine may write, from its arguments at entry (`entry`), never from the answer.
    fn destinations(entry: &Regs) -> Vec<Region>;
}

/// A planted fault (the tests'): a broken kernel, its answer changed after it made its stores.
#[cfg(test)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Fault {
    /// The first byte of the piece's first region written one off.
    Byte(Piece),
    /// The piece's first region left as it was (a write dropped).
    Drop(Piece),
    /// The returned x0 one off.
    X0(Piece),
}

#[cfg(test)]
thread_local! {
    pub(crate) static FAULT: Cell<Option<Fault>> = const { Cell::new(None) };
}

/// The planted fault, if any, applied to a done call of piece `k` in check mode: to the kernel's bytes (`got`, as the
/// copies hold them; `entry`, the region's bytes as the call found them) and to its answer.
#[cfg(test)]
fn plant(k: Piece, got: &mut [Option<Vec<u8>>], entry: Option<Vec<u8>>, d: &mut Done) {
    match FAULT.get() {
        Some(Fault::Byte(p)) if p == k => {
            if let Some(Some(b)) = got.first_mut() {
                b[0] = b[0].wrapping_add(1);
            }
        }
        Some(Fault::Drop(p)) if p == k => {
            if let (Some(g), Some(e)) = (got.first_mut(), entry) {
                *g = Some(e);
            }
        }
        Some(Fault::X0(p)) if p == k => d.x0 = d.x0.map(|v| v.wrapping_add(1)),
        _ => {}
    }
}

/// Whether the routine can write its frame: the stack pointer 16-byte aligned, `[sp - bytes, sp)` in the window and
/// outside the game's image.
fn stack_ok(sp: u64, bytes: u64) -> bool {
    if bytes == 0 {
        return true;
    }
    let Some(lo) = sp.checked_sub(bytes) else { return false };
    sp & 15 == 0 && native_hook::mem::host(lo, bytes).is_some() && !crate::in_image(lo, bytes)
}

/// The gate and frame checks, then the kernel and its stores.
fn answer<W: Whole, const CHECK: bool>(c: &Ctx) -> Result<Done, Reason> {
    if !gate_open(c.fpcr) {
        return Err(Reason::Gate);
    }
    if !stack_ok(c.x[31], W::STACK) {
        return Err(Reason::Stack);
    }
    if let Some((reg, bytes)) = W::OUTPUT
        && crate::in_image(c.x[reg], bytes)
    {
        return Err(Reason::Output);
    }
    if W::FRAME != 0 {
        crate::set_frame(c.x[31], W::FRAME);
    }
    let result = W::answer::<CHECK>(c);
    if W::FRAME != 0 {
        crate::set_frame(0, 0);
    }
    result
}

/// A done call's registers as the routine leaves what a caller can see: x0 where it returns a value, the flags it
/// raised that the lift keeps. The plain path's hand-back, and check mode's expected registers.
fn hand_back(r: &mut Regs, d: &Done) {
    if let Some(v) = d.x0 {
        r.x[0] = v;
    }
    r.fpsr |= u64::from(d.fpsr);
}

/// Whether the piece's code is the game's own (no patch of the build writes it, as far as the host can tell): asked
/// once, then one load a call.
#[inline]
fn stock<W: Whole>() -> bool {
    W::stock().is_none_or(Stock::is_stock)
}

/// A whole function's hook (the piece's callback calls it).
pub(crate) fn hook<W: Whole>(cx: &mut SiteCx<'_, '_>) -> i32 {
    let c = crate::ctx(cx);
    match crate::mode_at_call() {
        Mode::Off => 0,
        Mode::Check => {
            if W::inside().get() {
                return 0;
            }
            stats::begin();
            stats::count(W::PIECE, S::Calls, 1);
            if !stock::<W>() {
                // (patched or unknown code: not compared, the translated routine runs alone)
                stats::lifted(W::PIECE, Reason::Code);
                stats::call_done();
                return 0;
            }
            // SAFETY: the running hook's context.
            check::<W>(c, &unsafe { Regs::load(c) })
        }
        Mode::On => {
            let done = if !stock::<W>() {
                Err(Reason::Code)
            } else if ab_off() {
                Err(Reason::Ab)
            } else {
                // SAFETY: the running hook's context; read while nothing writes it.
                answer::<W, false>(unsafe { &*c })
            };
            match done {
                Ok(d) => {
                    // SAFETY: the running hook's context. Only the returned x0 and newly raised FPSR bits change.
                    unsafe {
                        if let Some(x0) = d.x0 {
                            (*c).x[0] = x0;
                        }
                        if d.fpsr != 0 {
                            (*c).fpsr |= u64::from(d.fpsr);
                        }
                    }
                    stats::plain_call(W::PIECE, None);
                    1
                }
                Err(why) => {
                    stats::plain_call(W::PIECE, Some(why));
                    0
                }
            }
        }
    }
}

/// Mark the exact range written on the plain path. Check mode only writes to private copies.
#[inline]
pub(crate) fn mark<const CHECK: bool>(at: u64, len: u64) {
    if !CHECK {
        native_hook::mem::mark(at, len);
    }
}

/// A region's bytes as they stand, `None` when it cannot be read.
fn copy(r: &Region) -> Option<Vec<u8>> {
    let mut b = vec![0u8; r.n];
    host_sys::mem::copy_out(r.at, &mut b).then_some(b)
}

/// The first byte of the regions that differs from `want`, in words.
fn diff(regions: &[Region], want: &[Option<Vec<u8>>]) -> Option<String> {
    for (r, w) in regions.iter().zip(want) {
        let Some(w) = w else { continue };
        let Some(got) = copy(r) else { return Some(format!("{}: unreadable after the call", r.what)) };
        if let Some(i) = (0..r.n).find(|&i| w[i] != got[i]) {
            return Some(format!("{} at {:#x}, byte {i}: host {:02x} lifted {:02x}", r.what, r.at, w[i], got[i]));
        }
    }
    None
}

/// Check mode (see the module's comment). A call that runs lifted on its own is answered 0.
fn check<W: Whole>(c: *mut Ctx, entry: &Regs) -> i32 {
    let k = W::PIECE;
    let regions = W::destinations(entry);
    let spans: Vec<(u64, u64)> = regions.iter().map(|r| (r.at, r.n as u64)).collect();
    #[cfg(test)]
    let first_entry = regions.first().and_then(copy);
    let copied = shadow::begin(&spans);
    // SAFETY: the running hook's context; read while nothing writes it.
    let done = answer::<W, true>(unsafe { &*c });
    let left = shadow::end(&spans);
    #[allow(unused_mut)]
    let mut d = match done {
        Ok(d) => d,
        Err(r) => {
            // (a decline writes nothing, in the copies either)
            if let Some(at) = left.changed {
                stats::mismatch(k, &format!("a declined call wrote: the byte at {at:#x}"));
            }
            stats::lifted(k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(k, S::Native, 1);
    #[allow(unused_mut)]
    let mut host = left.regions;
    #[cfg(test)]
    plant(k, &mut host, first_entry, &mut d);
    if !copied || !host_sys::call::has(W::FN) {
        // (a region the kernel's copies could not hold, or no lifted routine to run from here: the routine runs
        // lifted on its own, not compared)
        stats::count(k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    }
    W::inside().set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, W::FN) };
    W::inside().set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(k, S::Checked, 1);
        let mut want = entry.clone();
        hand_back(&mut want, &d);
        let x0 = d.x0.filter(|_| want.x[0] != got.x[0]).map(|v| format!("x0 host {v:#x} lifted {:#x}", got.x[0]));
        let outside = left.outside.map(|at| format!("the kernel wrote outside the routine's regions, at {at:#x}"));
        if let Some(what) = x0.or(outside).or_else(|| diff(&regions, &host)).or_else(|| seen_diff(&want, &got, 0)) {
            stats::mismatch(k, &what);
        }
    } else {
        stats::count(k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}
