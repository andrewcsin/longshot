//! The counts and the log: per piece, the calls, those answered natively, those left to the lifted code and why, and
//! in check mode the calls compared, not compared and the mismatches.
//!
//! Each thread counts in its own table and adds it to the totals every 256 calls; the totals go to the log at most
//! every 10 s, as a `crowd (HOS_NATIVE_CROWD=...) <piece>: calls ...; ...` line, and again at the close, with a
//! `crowd declines <piece>: ...` line a piece that puts every call left to the lifted code down to its reason
//! (`native_hook::stats` and `native_hook::declines`: the tables, the clock, the lines' packing and form).

use core::cell::RefCell;

use native_hook::declines::{Class, Key, Table, Why};
use native_hook::stats::{Lines, Local, Totals};

use crate::ffi;

/// A piece, as the counts and the log name it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Piece {
    Capsule,
    Agent,
    Choose,
}

pub(crate) const PIECES: usize = 3;

impl Piece {
    pub const ALL: [Piece; PIECES] = [Piece::Capsule, Piece::Agent, Piece::Choose];

    /// As the log names it: the piece and its game routine.
    pub fn name(self) -> &'static str {
        ["capsule f_820e2520", "agent f_820e1d60", "choose f_820e3140"][self as usize]
    }
}

/// What is counted of a piece: the calls and their outcomes, then a count a reason (see [`Reason`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum S {
    /// Calls.
    Calls,
    /// Calls answered natively.
    Native,
    /// Calls left to the lifted code (each put down to a reason).
    Lifted,
    /// Check mode: calls compared.
    Checked,
    /// Check mode: calls answered but not compared (the lifted routine could not be run from the hook).
    Unchecked,
    /// Check mode: calls whose results differed.
    Mismatch,
}

/// Why a call was left to the lifted code: the hook's own reasons, then the kernel's by code ([`ffi::WHY`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Reason {
    /// The float-mode gate: FPCR other than its default but FZ.
    Gate,
    /// `HOS_AB`'s side 1, which runs the switch off.
    Ab,
    /// A range the call writes outside the guest window (the kernel resolved it: never seen).
    Output,
    /// The kernel's reason, by its code.
    Kernel(i32),
}

const NAMED: usize = 6;
/// The hook's reasons, then one a kernel code, then the codes outside [`ffi::WHY`].
const REASONS: usize = 3 + ffi::WHY.len() + 1;
const COUNTS: usize = NAMED + REASONS;

impl Reason {
    fn slot(self) -> usize {
        NAMED
            + match self {
                Reason::Gate => 0,
                Reason::Ab => 1,
                Reason::Output => 2,
                Reason::Kernel(k) => {
                    3 + usize::try_from(k).ok().filter(|&k| k < ffi::WHY.len()).unwrap_or(ffi::WHY.len())
                }
            }
    }

    fn why(slot: usize) -> Why {
        let (what, cls) = match slot - NAMED {
            0 => ("gate: FPCR", Class::Call),
            1 => ("HOS_AB: the switch's side off", Class::Call),
            2 => ("memory: an output outside the window", Class::Call),
            k if k - 3 < ffi::WHY.len() => (ffi::WHY[k - 3], Class::Kernel),
            _ => (ffi::NO_REASON, Class::Kernel),
        };
        Why { what, cls }
    }
}

static TOTALS: Totals<PIECES, COUNTS> = Totals::new();

thread_local! {
    static LOCAL: RefCell<Local<PIECES, COUNTS>> = const { RefCell::new(Local::new()) };
}

/// `v` more of `s` for piece `k`, in this thread's table.
pub(crate) fn count(k: Piece, s: S, v: u64) {
    LOCAL.with_borrow_mut(|t| t.count(k as usize, s as usize, v));
}

/// A call of piece `k` left to the lifted code, for reason `r`.
pub(crate) fn lifted(k: Piece, r: Reason) {
    LOCAL.with_borrow_mut(|t| {
        t.count(k as usize, S::Lifted as usize, 1);
        t.count(k as usize, r.slot(), 1);
    });
}

/// A call ended: the thread's table into the totals every 256 calls, and the log's line when 10 s have passed.
pub(crate) fn call_done() {
    if LOCAL.with_borrow_mut(Local::call_done) {
        flush();
    }
}

fn flush() {
    LOCAL.with_borrow_mut(|t| t.flush(&TOTALS));
    if TOTALS.log_due() {
        log_line();
    }
}

/// The totals of piece `k`.
pub(crate) fn total(k: Piece, s: S) -> i64 {
    TOTALS.get(k as usize, s as usize)
}

/// The totals of piece `k` put down to reason `r`.
#[cfg(test)]
pub(crate) fn total_why(k: Piece, r: Reason) -> i64 {
    TOTALS.get(k as usize, r.slot())
}

/// The log's line (or lines: each holds whole pieces and stays under the logger's 1023 characters).
pub(crate) fn log_line() {
    let check = crate::mode() == crate::Mode::Check;
    let mut lines = Lines::new(format!("crowd (HOS_NATIVE_CROWD={})", if check { "check" } else { "1" }));
    let mut mism = 0;
    for k in Piece::ALL {
        let s = |x| total(k, x);
        mism += s(S::Mismatch);
        let mut part =
            format!(" {}: calls {}, native {}, lifted {}", k.name(), s(S::Calls), s(S::Native), s(S::Lifted));
        if check {
            part += &format!(
                ", compared {}, not compared {}, MISMATCHES {}",
                s(S::Checked),
                s(S::Unchecked),
                s(S::Mismatch)
            );
        }
        lines.push(&part);
    }
    lines.end(&if check { format!("; MISMATCHES in all {mism}") } else { String::new() });
}

/// Piece `k`'s calls and its reasons, from the totals (a call is one record).
fn table(k: Piece) -> Table {
    let calls = total(k, S::Calls);
    let lifted = total(k, S::Lifted);
    let keys = (NAMED..COUNTS)
        .map(|slot| (slot, TOTALS.get(k as usize, slot)))
        .filter(|&(_, n)| n > 0)
        .map(|(slot, n)| Key { why: Reason::why(slot), calls: n, records: n, captured: 0 })
        .collect();
    Table { calls, declined: lifted, records: calls, lifted, keys }
}

/// At the close: this thread's counts into the totals, the count line, and a declines line a piece.
pub(crate) fn end() {
    LOCAL.with_borrow_mut(|t| t.flush(&TOTALS));
    log_line();
    for k in Piece::ALL {
        table(k).log(&format!("crowd declines {}", k.name()));
    }
}

/// Check mode: a call of piece `k` whose results differed: counted, and the first of the run said in the log (`what`:
/// where).
pub(crate) fn mismatch(k: Piece, what: &str) {
    TOTALS.add(k as usize, S::Mismatch as usize, 1);
    if TOTALS.first_report() {
        host_sys::log::info(&format!("crowd: MISMATCH (the first) in {}: {what}", k.name()));
    }
}

/// This thread's counts into the totals now (a test's, before it reads them).
#[cfg(test)]
pub(crate) fn flush_now() {
    flush();
}

/// The totals and the first-mismatch report back at zero (a test's).
#[cfg(test)]
pub(crate) fn reset() {
    LOCAL.with_borrow_mut(Local::reset);
    TOTALS.reset();
}
