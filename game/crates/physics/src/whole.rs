//! The whole functions' hook, shared by the eight pieces (each an `entry` site that can return). Each piece says what
//! is its own ([`Whole`]): how its kernel is called on the routine's arguments, what the routine returns, and which
//! regions the routine may write, found from its arguments.
//!
//! The plain path: the float-mode gate; every region the routine may write outside the game's loaded image
//! ([`crate::in_image`]) or the call is declined before anything is written (a kernel given [`crate::store`] for its
//! stores refuses them there itself); then the kernel, which reads what
//! the routine reads and, done, makes the routine's stores itself (the contact set-up's kernel hands them to its hook,
//! which makes them in order); the regions are marked for the renderer's write watch, x0 is set where the routine
//! returns a value, a status flag the kernel reports that the lift keeps (QC) is ORed into FPSR, and the hook answers
//! non-zero: the routine returns at once. A call the kernel declines has written nothing and is answered 0: the lifted
//! routine runs.
//!
//! What a caller can see of a routine is the memory it writes, its return value and the callee-saved registers (which
//! the routine leaves as they were, as the hook does). Everything else it leaves (its scratch registers, the flags, its
//! frame) is dead at its return: no caller reads one before writing it (docs/dev/reference/native-physics/README.md).
//!
//! Check mode: the regions the routine may write (from its arguments, never from what the kernel wrote) copied; the
//! kernel run, its bytes kept aside, and the bytes it changed put back (only those: a byte the call leaves alone is
//! never written by the hook); the lifted routine run from the hook (its own hook answering 0 meanwhile); then every
//! byte of every region compared with the kernel's, x0 where the routine returns a value, the callee-saved registers
//! and FPSR (the entry's, with the kernel's QC). A region that cannot be read is left out (neither can write it). A
//! declined call is compared too: its regions must be as they were (a decline writes nothing).

use core::cell::Cell;
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::seen_diff;
use native_hook::mem::mark;

use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// A region a routine may write: its guest address, its bytes, what it is (for a mismatch's words).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Region {
    pub at: u64,
    pub n: usize,
    pub what: &'static str,
}

/// A done call: the value the routine returns in x0 (`None`: it returns nothing), the float status flags it raises
/// that the lift keeps (ORed into FPSR).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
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
    /// Whether the kernel refuses its own stores in the game's image (it is given [`crate::store`] for them): then
    /// the hook does not refuse the call for a region the routine writes only on some paths.
    const STORES_CHECKED: bool = false;

    /// Whether the hook is running the lifted routine on this thread (its own call then runs lifted).
    fn inside() -> &'static LocalKey<Cell<bool>>;
    /// The kernel on the routine's arguments (`c`: the context at entry, behind the gate): done, its stores made; or
    /// why the call runs lifted, nothing written.
    fn answer(c: &Ctx) -> Result<Done, Reason>;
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
}

#[cfg(test)]
thread_local! {
    pub(crate) static FAULT: Cell<Option<Fault>> = const { Cell::new(None) };
}

/// The planted fault, if any, applied to a done call of piece `k` (`before`: its regions' entry bytes).
#[cfg(test)]
fn plant(k: Piece, regions: &[Region], before: &[Option<Vec<u8>>]) {
    let Some(r) = regions.first() else { return };
    match FAULT.get() {
        Some(Fault::Byte(p)) if p == k => {
            if let Some(h) = crate::guest(r.at, 1) {
                // SAFETY: the host pointer of a guest byte the call wrote.
                unsafe { *h = (*h).wrapping_add(1) };
            }
        }
        Some(Fault::Drop(p)) if p == k => {
            if let (Some(b), Some(h)) = (&before[0], crate::guest(r.at, r.n as u64)) {
                // SAFETY: the host pointer of the region's n bytes; `b` holds n bytes.
                unsafe { core::ptr::copy_nonoverlapping(b.as_ptr(), h, b.len()) };
            }
        }
        _ => {}
    }
}

/// The kernel's answer on the context `c` (its stores made), or why the call runs lifted (nothing written): the gate,
/// the regions the routine may write outside the game's image, the routine's frame set for the resolvers.
fn answer<W: Whole>(c: &Ctx, regions: &[Region]) -> Result<Done, Reason> {
    if !gate_open(c.fpcr) {
        return Err(Reason::Gate);
    }
    if !W::STORES_CHECKED && regions.iter().any(|r| r.n != 0 && crate::in_image(r.at, r.n as u64)) {
        return Err(Reason::Output);
    }
    crate::set_frame(c.x[31], W::FRAME);
    let r = W::answer(c);
    crate::set_frame(0, 0);
    r
}

/// A done call's registers: x0 where the routine returns a value, the flags it raised that the lift keeps.
///
/// # Safety
///
/// `c` is the running hook's context.
unsafe fn hand_back(c: *mut Ctx, d: Done) {
    // SAFETY: the caller's.
    unsafe {
        if let Some(v) = d.x0 {
            (*c).x[0] = v;
        }
        (*c).fpsr |= u64::from(d.fpsr);
    }
}

/// A whole function's hook (the piece's callback calls it).
pub(crate) fn hook<W: Whole>(cx: &mut SiteCx<'_, '_>) -> i32 {
    if W::inside().get() {
        return 0;
    }
    let mode = crate::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    let k = W::PIECE;
    stats::count(k, S::Calls, 1);
    // SAFETY: the running hook's context.
    let entry = unsafe { Regs::load(c) };
    if mode == Mode::Check {
        return check::<W>(c, &entry);
    }
    if ab_off() {
        stats::lifted(k, Reason::Ab);
        stats::call_done();
        return 0;
    }
    let regions = W::destinations(&entry);
    // SAFETY: the running hook's context; read while nothing writes it.
    let done = answer::<W>(unsafe { &*c }, &regions);
    match done {
        Ok(d) => {
            for r in &regions {
                mark(r.at, r.n as u64);
            }
            // SAFETY: as above.
            unsafe { hand_back(c, d) };
            stats::count(k, S::Native, 1);
        }
        Err(r) => stats::lifted(k, r),
    }
    stats::call_done();
    i32::from(done.is_ok())
}

/// A region's bytes as they stand, `None` when it cannot be read.
fn copy(r: &Region) -> Option<Vec<u8>> {
    let mut b = vec![0u8; r.n];
    host_sys::mem::copy_out(r.at, &mut b).then_some(b)
}

/// The bytes of `r` that differ from `old` put back to `old`'s (the others never written).
fn put_back(r: &Region, old: &[u8]) {
    let Some(now) = copy(r) else { return };
    let Some(h) = crate::guest(r.at, r.n as u64).or_else(|| native_hook::mem::host(r.at, r.n as u64)) else { return };
    for (i, (&o, &n)) in old.iter().zip(&now).enumerate() {
        if o != n {
            // SAFETY: `h` is the host pointer of the region's n bytes, i < n.
            unsafe { *h.add(i) = o };
        }
    }
}

/// The first byte of the regions that differs from `want`, in words (`who`: whose bytes `want` are).
fn diff(regions: &[Region], want: &[Option<Vec<u8>>], who: &str) -> Option<String> {
    for (r, w) in regions.iter().zip(want) {
        let Some(w) = w else { continue };
        let Some(got) = copy(r) else { return Some(format!("{}: unreadable after the call", r.what)) };
        if let Some(i) = (0..r.n).find(|&i| w[i] != got[i]) {
            return Some(format!("{} at {:#x}, byte {i}: {who} {:02x} lifted {:02x}", r.what, r.at, w[i], got[i]));
        }
    }
    None
}

/// Check mode (see the module's comment). A call that runs lifted on its own is answered 0.
fn check<W: Whole>(c: *mut Ctx, entry: &Regs) -> i32 {
    let k = W::PIECE;
    let regions = W::destinations(entry);
    let before: Vec<Option<Vec<u8>>> = regions.iter().map(copy).collect();
    // SAFETY: the running hook's context; read while nothing writes it.
    let done = answer::<W>(unsafe { &*c }, &regions);
    let d = match done {
        Ok(d) => d,
        Err(r) => {
            // (a decline writes nothing: what it left is compared with the entry bytes, and put back)
            if let Some(what) = diff(&regions, &before, "entry") {
                stats::mismatch(k, &format!("a declined call wrote: {what}"));
                for (r, b) in regions.iter().zip(&before) {
                    if let Some(b) = b {
                        put_back(r, b);
                    }
                }
            }
            stats::lifted(k, r);
            stats::call_done();
            return 0;
        }
    };
    #[cfg(test)]
    plant(k, &regions, &before);
    // (the kernel's bytes kept aside, then the entry bytes put back where it changed them, for the lifted routine)
    let host: Vec<Option<Vec<u8>>> =
        regions.iter().zip(&before).map(|(r, b)| b.as_ref().and_then(|_| copy(r))).collect();
    for (r, b) in regions.iter().zip(&before) {
        if let Some(b) = b {
            put_back(r, b);
        }
    }
    stats::count(k, S::Native, 1);
    if !host_sys::call::has(W::FN) || host.iter().zip(&before).any(|(h, b)| h.is_none() && b.is_some()) {
        // (no lifted routine to run from here, or a region unreadable after the kernel: the routine runs lifted on
        // its own, not compared)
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
        want.fpsr |= u64::from(d.fpsr);
        let x0 = d.x0.filter(|&v| v != got.x[0]).map(|v| format!("x0 host {v:#x} lifted {:#x}", got.x[0]));
        if let Some(what) = x0.or_else(|| diff(&regions, &host, "host")).or_else(|| seen_diff(&want, &got, 0)) {
            stats::mismatch(k, &what);
        }
    } else {
        stats::count(k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}
