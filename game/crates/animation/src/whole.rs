//! The whole-function hooks for rotation rows, curves, world matrices and bone matrices. The offline blend tests
//! use the same entry path. Each piece implements [`Whole`] to call its kernel, describe the answer's writes and
//! return value, and find the regions the routine may write from its arguments.
//!
//! The plain path: the piece's code the game's own (no ExeFS patch of the build writes it), the float-mode gate, then
//! the kernel, which reads what the routine reads and writes nothing (its answer is staged in the thread's buffers);
//! every range the answer writes must be accepted by [`crate::store`] (in the guest window, outside the game's image)
//! or the call is declined before anything is written; then the bytes are stored in the routine's order and marked for
//! the renderer's write watch, x0 is set where the routine returns a value, and the hook answers non-zero: the routine
//! returns at once. A call the kernel declines is answered 0, nothing written: the lifted routine runs.
//!
//! What a caller can see of a routine is the memory it writes, its return value and the callee-saved registers (which
//! the routine leaves as they were, as the hook does). Everything else it leaves (its scratch registers, the flags) is
//! dead at its return: no caller reads one before writing it (docs/dev/reference/native-animation/README.md). FPSR:
//! [`crate::gate_open`].
//!
//! Check mode: the kernel's answer is kept aside, the routine's possible destinations (from its arguments) copied, the
//! lifted routine run from the hook (its own hook answering 0 meanwhile), and the lifted bytes of every destination
//! compared with the copy as the kernel's answer would leave it, then x0 (where the routine returns a value, or keeps
//! the caller's), the callee-saved registers and FPSR. A destination the answer does not write must come out of the
//! lifted routine unchanged.

use core::cell::{Cell, RefCell};
use std::thread::LocalKey;

use game_sites::SiteCx;
use host_sys::ctx::Ctx;
use native_hook::Regs;
use native_hook::check::seen_diff;
use native_hook::mem::mark;

use crate::stats::{self, Piece, Reason, S};
use crate::{Mode, ab_off, gate_open};

/// A region a routine may write: its guest address, its bytes, what it is (for a mismatch's words), and the size of
/// its records (a mismatch says the record and the byte in it; 0: the byte alone).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) struct Region {
    pub at: u64,
    pub n: usize,
    pub what: &'static str,
    pub unit: usize,
}

/// What a routine leaves in x0 that its caller may read.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Ret {
    /// It returns nothing and never writes x0: x0 as at entry (the hook leaves it so).
    Kept,
    /// It returns this value.
    Value(u64),
    /// It returns nothing, and x0 as it leaves it is read by no caller (not compared).
    Dead,
}

/// A whole function's piece.
pub(crate) trait Whole {
    /// The piece, as counted and logged.
    const PIECE: Piece;
    /// The routine (run from the hook in check mode).
    const FN: u64;
    /// What it leaves in x0.
    const RET: Ret;
    /// The stack it and its callees use below the stack pointer at entry (its frame written before its inputs are
    /// read): an input or an output there is declined. 0 for a leaf with no frame.
    const FRAME: u64;
    /// The routine's code and what its kernel computes in place of the routines it calls ([`crate::layout`]): the
    /// call runs translated unless it is the game's own. `None` for a piece installed on no site (the blends).
    fn code() -> Option<&'static native_hook::Stock>;
    /// The kernel's staged answer.
    type Staged: 'static;

    /// The thread's staging buffers.
    fn staged() -> &'static LocalKey<RefCell<Self::Staged>>;
    /// Whether the hook is running the lifted routine on this thread (its own call then runs lifted).
    fn inside() -> &'static LocalKey<Cell<bool>>;
    /// The kernel on the routine's arguments (`c`: the context at entry, behind the gate): done, its writes staged in
    /// `s`; or why the call runs lifted. Writes nothing in guest memory.
    fn answer(c: &Ctx, s: &mut Self::Staged) -> Result<(), Reason>;
    /// The answer's writes, in the routine's order.
    fn writes(s: &Self::Staged, f: &mut dyn FnMut(u64, &[u8]));
    /// The ranges [`crate::store`] must accept before any write (each must cover writes; by default each write's).
    fn outputs(s: &Self::Staged, f: &mut dyn FnMut(u64, u64)) {
        Self::writes(s, &mut |at, b| f(at, b.len() as u64));
    }
    /// The regions the routine may write, from its arguments at entry (`entry`), never from the answer.
    fn destinations(entry: &Regs) -> Vec<Region>;
    /// The plain path's stores: each write's bytes in order, each range marked for the renderer's write watch.
    fn publish(s: &mut Self::Staged) {
        Self::writes(s, &mut |at, b| {
            // (accepted by store before: in the window)
            if let Some(p) = native_hook::mem::host(at, b.len() as u64) {
                // SAFETY: `p` is the host pointer of the b.len() guest bytes at `at`; `b` the kernel's answer, apart.
                unsafe { core::ptr::copy_nonoverlapping(b.as_ptr(), p, b.len()) };
                mark(at, b.len() as u64);
            }
        });
    }
    /// The piece's switch at a call (the leaf pieces' `HOS_NATIVE_ANIMATION` by default).
    fn mode_at_call() -> Mode {
        crate::mode_at_call()
    }
    /// Whether `HOS_AB` runs this call on its switch's off side (plain path only).
    fn ab_off() -> bool {
        ab_off()
    }
}

/// Every output of the staged answer accepted by [`crate::store`].
fn outputs_ok<W: Whole>(s: &W::Staged) -> bool {
    let mut ok = true;
    W::outputs(s, &mut |at, n| ok &= n == 0 || !crate::store(at, n).is_null());
    ok
}

/// The kernel's answer on the context `c` (staged), its outputs accepted, or why the call runs lifted.
fn answer<W: Whole>(c: &Ctx, s: &mut W::Staged) -> Result<(), Reason> {
    if W::code().is_some_and(|code| !code.is_stock()) {
        return Err(Reason::Patched);
    }
    if !gate_open(c.fpcr) {
        return Err(Reason::Gate);
    }
    if W::FRAME != 0 {
        crate::set_frame(c.x[31], W::FRAME);
    }
    let r = W::answer(c, s).and_then(|()| if outputs_ok::<W>(s) { Ok(()) } else { Err(Reason::Output) });
    if W::FRAME != 0 {
        crate::set_frame(0, 0);
    }
    r
}

/// The plain path's stores ([`Whole::publish`]), then x0.
fn store<W: Whole>(s: &mut W::Staged, c: *mut Ctx) {
    W::publish(s);
    if let Ret::Value(v) = W::RET {
        // SAFETY: the running hook's context: the routine's return value.
        unsafe { (*c).x[0] = v };
    }
}

/// A whole function's hook (the piece's callback calls it).
pub(crate) fn hook<W: Whole>(cx: &mut SiteCx<'_, '_>) -> i32 {
    let mode = W::mode_at_call();
    if mode == Mode::Off {
        return 0;
    }
    let c = crate::ctx(cx);
    let k = W::PIECE;
    if mode == Mode::Check {
        if W::inside().get() {
            return 0;
        }
        stats::count(k, S::Calls, 1);
        return check::<W>(c);
    }
    if W::ab_off() {
        return stats::plain_done(k, Err(Reason::Ab));
    }
    let done = W::staged().with_borrow_mut(|s| {
        // SAFETY: the running hook's context; read while nothing writes it.
        answer::<W>(unsafe { &*c }, s).map(|()| store::<W>(s, c))
    });
    stats::plain_done(k, done)
}

/// Check mode's expected bytes: each destination's entry bytes with the answer's writes laid over them in order; and
/// the first range the answer writes that no destination covers (a mismatch in itself: the routine cannot write it).
struct Expected {
    regions: Vec<(Region, Vec<u8>)>,
    outside: Option<(u64, usize)>,
}

impl Expected {
    /// The destinations (with every range the answer writes, should one fall outside them) copied now, before the
    /// lifted routine runs, then the answer's bytes laid over them. A destination of the inputs that cannot be read is
    /// left out (the routine cannot write it either); `None` (not compared) only when a range the answer writes
    /// cannot be read.
    fn new<W: Whole>(entry: &Regs, s: &W::Staged) -> Option<Self> {
        let mut writes: Vec<(u64, Vec<u8>)> = Vec::new();
        W::writes(s, &mut |at, b| writes.push((at, b.to_vec())));
        let mut all: Vec<(Region, bool)> = W::destinations(entry).into_iter().map(|d| (d, false)).collect();
        // (the destinations' union, merged, to test each write against: a write may run across two that touch)
        let mut union: Vec<(u64, u64)> = all.iter().map(|(d, _)| (d.at, d.at.wrapping_add(d.n as u64))).collect();
        union.sort_unstable();
        let mut merged: Vec<(u64, u64)> = Vec::with_capacity(union.len());
        for (lo, hi) in union {
            match merged.last_mut() {
                Some(m) if lo <= m.1 => m.1 = m.1.max(hi),
                _ => merged.push((lo, hi)),
            }
        }
        let mut outside = None;
        for (at, b) in &writes {
            let (at, end) = (*at, *at + b.len() as u64);
            let i = merged.partition_point(|m| m.1 <= at);
            if !merged.get(i).is_some_and(|m| m.0 <= at && end <= m.1) {
                outside.get_or_insert((at, b.len()));
            }
            match all.iter_mut().find(|(d, _)| d.at <= at && end <= d.at + d.n as u64) {
                Some(d) => d.1 = true,
                None => all.push((
                    Region { at, n: b.len(), what: "a write outside the routine's destinations", unit: 0 },
                    true,
                )),
            }
        }
        let mut regions = Vec::with_capacity(all.len());
        for (d, written) in all {
            let mut b = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut b) {
                if written {
                    return None;
                }
                continue;
            }
            for (at, w) in &writes {
                let (lo, hi) = (d.at.max(*at), (d.at + d.n as u64).min(*at + w.len() as u64));
                if lo < hi {
                    let (n, from, to) = ((hi - lo) as usize, (lo - *at) as usize, (lo - d.at) as usize);
                    b[to..to + n].copy_from_slice(&w[from..from + n]);
                }
            }
            regions.push((d, b));
        }
        Some(Self { regions, outside })
    }

    /// The first destination byte left otherwise, in words.
    fn diff(&self) -> Option<String> {
        if let Some((at, n)) = self.outside {
            return Some(format!("the host wrote {n} bytes at {at:#x}, outside every region the routine may write"));
        }
        for (d, want) in &self.regions {
            let mut got = vec![0u8; d.n];
            if !host_sys::mem::copy_out(d.at, &mut got) {
                return Some(format!("{}: unreadable after the lifted code", d.what));
            }
            if let Some(i) = (0..d.n).find(|&i| want[i] != got[i]) {
                return Some(match (i.checked_div(d.unit), i.checked_rem(d.unit)) {
                    (Some(r), Some(b)) => {
                        format!("{} {r} byte {b}: host {:02x} lifted {:02x}", d.what, want[i], got[i])
                    }
                    _ => format!("{} byte {i}: host {:02x} lifted {:02x}", d.what, want[i], got[i]),
                });
            }
        }
        None
    }
}

/// Check mode: the kernel's answer aside, the destinations copied, the lifted routine run from the hook, both
/// compared. A declined call is answered 0 (the lifted routine runs, nothing to compare).
fn check<W: Whole>(c: *mut Ctx) -> i32 {
    let k = W::PIECE;
    // SAFETY: the running hook's context.
    let entry = unsafe { Regs::load(c) };
    // (the expected bytes copied out before the lifted routine runs: no borrow of the staging held across it)
    let expected = W::staged().with_borrow_mut(|s| {
        // SAFETY: as above; read while nothing writes it.
        answer::<W>(unsafe { &*c }, s).map(|()| Expected::new::<W>(&entry, s))
    });
    let expected = match expected {
        Ok(e) => e,
        Err(r) => {
            stats::lifted(k, r);
            stats::call_done();
            return 0;
        }
    };
    stats::count(k, S::Native, 1);
    let Some(expected) = expected.filter(|_| host_sys::call::has(W::FN)) else {
        // (no lifted routine to run from here, or a destination unreadable: the routine runs lifted on its own, not
        // compared)
        stats::count(k, S::Unchecked, 1);
        stats::call_done();
        return 0;
    };
    W::inside().set(true);
    // SAFETY: `c` is the running hook's own context, which the lifted code hands nothing else during the hook.
    let ran = unsafe { host_sys::call::run_on(c, W::FN) };
    W::inside().set(false);
    if ran {
        // SAFETY: as above.
        let got = unsafe { Regs::load(c) };
        stats::count(k, S::Checked, 1);
        let x0 = match W::RET {
            Ret::Kept => Some(entry.x[0]),
            Ret::Value(v) => Some(v),
            Ret::Dead => None,
        };
        let d = match x0 {
            Some(want) if want != got.x[0] => Some(format!("x0 host {want:#x} lifted {:#x}", got.x[0])),
            _ => expected.diff().or_else(|| seen_diff(&entry, &got, 0)),
        };
        if let Some(what) = d {
            stats::mismatch(k, &what);
        }
    } else {
        stats::count(k, S::Unchecked, 1);
    }
    stats::call_done();
    // (the lifted routine ran: its result stays)
    i32::from(ran)
}

/// A guest word the routine would read (for check mode's destinations), by a copy that never faults; `None` when it
/// cannot be read.
pub(crate) fn peek<const N: usize>(a: u64) -> Option<[u8; N]> {
    let mut b = [0u8; N];
    host_sys::mem::copy_out(a, &mut b).then_some(b)
}
