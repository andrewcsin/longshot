//! The counts and the log: per pass, the calls done all natively, partly, lifted (and of those for the float mode),
//! the records each way, and in check mode the calls compared, not compared and the mismatches.
//!
//! Each thread counts in its own table and adds it to the totals every 256 calls; the totals go to the log at most
//! every 10 s, as `cloth (HOS_NATIVE_CLOTH=...) <pass>: calls ...; ...` lines of whole passes (`native_hook::stats`:
//! the tables, the clock, the lines' packing; the passes, the counts and the lines' words are the cloth's).

use core::cell::RefCell;

use native_hook::stats::{Lines, Local, Totals};

/// A piece, as the counts and the log name it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Pass {
    Bend,
    Link,
    BendLink,
    Anchor,
    Tether,
    Aabb,
    Cull,
    Pm,
    Verlet,
    CapRec,
    CapTail,
    SphRec,
    Skin,
    Bones,
}

pub(crate) const PASSES: usize = 14;

impl Pass {
    pub const ALL: [Pass; PASSES] = [
        Pass::Bend,
        Pass::Link,
        Pass::BendLink,
        Pass::Anchor,
        Pass::Tether,
        Pass::Aabb,
        Pass::Cull,
        Pass::Pm,
        Pass::Verlet,
        Pass::CapRec,
        Pass::CapTail,
        Pass::SphRec,
        Pass::Skin,
        Pass::Bones,
    ];

    /// As the log names it: the piece and its game routine.
    pub fn name(self) -> &'static str {
        [
            "bend f_81c7f880",
            "link f_81c86720",
            "bend link f_81c7d2e0",
            "anchor f_81c7bd00",
            "tether f_81c88940",
            "aabb f_81b38800",
            "cull f_81b5a3c0",
            "pm f_81cdff40",
            "verlet f_81c66a60",
            "capsule f_81b8c000",
            "capsule tail f_81b8c000",
            "sphere f_81c1a240",
            "skin f_81db9a40",
            "bones f_81ce6500",
        ][self as usize]
    }

    /// As a capture file names it (`cloth_<addr>.bin`).
    pub fn addr(self) -> &'static str {
        [
            "81c7f880",
            "81c86720",
            "81c7d2e0",
            "81c7bd00",
            "81c88940",
            "81b38800",
            "81b5a3c0",
            "81cdff40",
            "81c66a60",
            "81b8c000",
            "81b8c000t",
            "81c1a240",
            "81db9a40",
            "81ce6500",
        ][self as usize]
    }
}

/// What is counted of a pass.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum S {
    /// Calls.
    Calls,
    /// Calls done all natively.
    All,
    /// Calls done in part natively.
    Part,
    /// Calls declined (lifted).
    Declined,
    /// Calls declined for the float mode.
    Gate,
    /// Records done natively.
    RecNative,
    /// Records left to the lifted code.
    RecLifted,
    /// Check mode: calls compared.
    Checked,
    /// Check mode: calls not compared (done in part, or the copy could not see what the game sees).
    Unchecked,
    /// Check mode: calls whose results differed.
    Mismatch,
}

const STATS: usize = 10;

static TOTALS: Totals<PASSES, STATS> = Totals::new();

thread_local! {
    static LOCAL: RefCell<Local<PASSES, STATS>> = const { RefCell::new(Local::new()) };
}

/// `v` more of `s` for pass `k`, in this thread's table.
pub(crate) fn count(k: Pass, s: S, v: u64) {
    LOCAL.with_borrow_mut(|t| t.count(k as usize, s as usize, v));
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
        crate::declines::log_if_on();
    }
}

/// The totals of pass `k`.
pub(crate) fn total(k: Pass, s: S) -> i64 {
    TOTALS.get(k as usize, s as usize)
}

/// The log's line (or lines: each holds whole passes and stays under the logger's 1023 characters).
pub(crate) fn log_line() {
    let check = crate::mode() == crate::Mode::Check;
    let mut lines = Lines::new(format!("cloth (HOS_NATIVE_CLOTH={})", if check { "check" } else { "1" }));
    let mut mism = 0;
    for k in Pass::ALL {
        let s = |x| total(k, x);
        mism += s(S::Mismatch);
        let mut part = format!(
            " {}: calls {} (native {}, partly {}, lifted {} of which FPCR {}), records {} native {} lifted",
            k.name(),
            s(S::Calls),
            s(S::All),
            s(S::Part),
            s(S::Declined),
            s(S::Gate),
            s(S::RecNative),
            s(S::RecLifted)
        );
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

/// Check mode: a call of pass `k` (`records` its records) whose results differed: counted, and the first of the run
/// said in the log (`what`: where).
pub(crate) fn mismatch(k: Pass, records: u64, what: &str) {
    TOTALS.add(k as usize, S::Mismatch as usize, 1);
    if TOTALS.first_report() {
        host_sys::log::info(&format!(
            "cloth: MISMATCH (the first) in {}, a call of {records} records: {what}",
            k.name()
        ));
    }
}

/// Check mode: the anchor pass's own mismatch (its kernel writes guest memory itself): `what` the kernel did.
pub(crate) fn anchor_mismatch(what: &str) {
    TOTALS.add(Pass::Anchor as usize, S::Mismatch as usize, 1);
    if TOTALS.first_report() {
        host_sys::log::info(&format!("cloth: MISMATCH (the first) in {}: the kernel {what}", Pass::Anchor.name()));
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
