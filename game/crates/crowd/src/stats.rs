//! The counts and the log: per piece, the calls, those answered natively, those left to the lifted code and why, and
//! in check mode the calls compared, not compared and the mismatches.
//!
//! Each thread counts in a table of its own that it alone writes (plain relaxed loads and stores, no lock and no
//! locked add), registered once in a list the totals are read from: so the close reads every worker's counts as they
//! stand, the last calls of a worker that never reached a flush included, and nothing waits for a thread to end. The
//! totals go to the log at most every 10 s (asked every 256 calls of a thread), as a
//! `crowd (HOS_NATIVE_CROWD=...) <piece>: calls ...; ...` line, and again at the close, with a
//! `crowd declines <piece>: ...` line a piece that puts every call left to the lifted code down to its reason
//! (`native_hook::stats` and `native_hook::declines`: the log's clock, the first-mismatch flag, the lines' packing and
//! form; cloth keeps its own flush-every-256 tables, unchanged).

use core::cell::Cell;
use core::sync::atomic::{AtomicI64, Ordering::Relaxed};
use std::sync::Mutex;

use native_hook::declines::{Class, Key, Table, Why};
use native_hook::stats::{FLUSH_CALLS, Lines, Totals};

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
    /// Check mode: calls answered but not compared (the lifted routine could not be run from the hook, the loop's
    /// way out has no site, or a loop's answer was left at its way out unreached).
    Unchecked,
    /// Check mode: calls whose results differed.
    Mismatch,
    /// Check mode: loop answers waiting for their way out (counted as not compared at the close).
    Pending,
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
    /// The choice loop: the zero register its set-up clears is not zero.
    Zero,
    /// The choice loop: a frame word it reads is not in the window.
    Frame,
    /// The kernel's reason, by its code.
    Kernel(i32),
}

const NAMED: usize = 7;
/// The hook's reasons, then one a kernel code, then the codes outside [`ffi::WHY`].
const REASONS: usize = 5 + ffi::WHY.len() + 1;
const COUNTS: usize = NAMED + REASONS;

impl Reason {
    fn slot(self) -> usize {
        NAMED
            + match self {
                Reason::Gate => 0,
                Reason::Ab => 1,
                Reason::Output => 2,
                Reason::Zero => 3,
                Reason::Frame => 4,
                Reason::Kernel(k) => {
                    5 + usize::try_from(k).ok().filter(|&k| k < ffi::WHY.len()).unwrap_or(ffi::WHY.len())
                }
            }
    }

    fn why(slot: usize) -> Why {
        let (what, cls) = match slot - NAMED {
            0 => ("gate: FPCR", Class::Call),
            1 => ("HOS_AB: the switch's side off", Class::Call),
            2 => ("memory: an output outside the window", Class::Call),
            3 => ("value: the loop's zero register not zero", Class::Call),
            4 => ("memory: the loop's frame words", Class::Call),
            k if k - 5 < ffi::WHY.len() => (ffi::WHY[k - 5], Class::Kernel),
            _ => (ffi::NO_REASON, Class::Kernel),
        };
        Why { what, cls }
    }
}

/// The log's clock, the first-mismatch flag and the mismatches (added at once, from any thread).
static TOTALS: Totals<PIECES, COUNTS> = Totals::new();

/// A thread's counts: written by that thread alone, read by any.
struct Cells([[AtomicI64; COUNTS]; PIECES]);

/// Every thread's counts, each registered at its first count and kept for the run (a worker thread's few bytes).
static TABLES: Mutex<Vec<&'static Cells>> = Mutex::new(Vec::new());

thread_local! {
    static MINE: &'static Cells = {
        let t: &'static Cells = Box::leak(Box::new(Cells([const { [const { AtomicI64::new(0) }; COUNTS] }; PIECES])));
        TABLES.lock().unwrap_or_else(std::sync::PoisonError::into_inner).push(t);
        t
    };
    static CALLS: Cell<u32> = const { Cell::new(0) };
}

fn add(k: Piece, slot: usize, v: i64) {
    MINE.with(|t| {
        let c = &t.0[k as usize][slot];
        // (this thread alone writes the cell: a plain load and store, no locked add)
        c.store(c.load(Relaxed) + v, Relaxed);
    });
}

/// `v` more (or fewer) of `s` for piece `k`, in this thread's table.
pub(crate) fn count(k: Piece, s: S, v: i64) {
    add(k, s as usize, v);
}

/// A call of piece `k` left to the lifted code, for reason `r`.
pub(crate) fn lifted(k: Piece, r: Reason) {
    add(k, S::Lifted as usize, 1);
    add(k, r.slot(), 1);
}

/// A call ended: every 256 calls of the thread, the log's line when 10 s have passed.
pub(crate) fn call_done() {
    let n = CALLS.get() + 1;
    CALLS.set(if n >= FLUSH_CALLS { 0 } else { n });
    if n >= FLUSH_CALLS && TOTALS.log_due() {
        log_line();
    }
}

fn get(k: Piece, slot: usize) -> i64 {
    let tables = TABLES.lock().unwrap_or_else(std::sync::PoisonError::into_inner);
    TOTALS.get(k as usize, slot) + tables.iter().map(|t| t.0[k as usize][slot].load(Relaxed)).sum::<i64>()
}

/// The totals of piece `k`: every thread's counts as they stand.
pub(crate) fn total(k: Piece, s: S) -> i64 {
    get(k, s as usize)
}

/// The totals of piece `k` put down to reason `r`.
#[cfg(test)]
pub(crate) fn total_why(k: Piece, r: Reason) -> i64 {
    get(k, r.slot())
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
                s(S::Unchecked) + s(S::Pending),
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
        .map(|slot| (slot, get(k, slot)))
        .filter(|&(_, n)| n > 0)
        .map(|(slot, n)| Key { why: Reason::why(slot), calls: n, records: n, captured: 0 })
        .collect();
    Table { calls, declined: lifted, records: calls, lifted, keys }
}

/// At the close: the count line and a declines line a piece, from every thread's counts as they stand (a loop answer
/// still waiting for its way out is said as not compared).
pub(crate) fn end() {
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

/// (a test's: the counts are read as they stand; kept so the tests read as cloth's)
#[cfg(test)]
pub(crate) fn flush_now() {}

/// Every thread's counts, the clock and the first-mismatch report back at zero (a test's).
#[cfg(test)]
pub(crate) fn reset() {
    for t in TABLES.lock().unwrap_or_else(std::sync::PoisonError::into_inner).iter() {
        for row in &t.0 {
            for c in row {
                c.store(0, Relaxed);
            }
        }
    }
    CALLS.set(0);
    TOTALS.reset();
}
