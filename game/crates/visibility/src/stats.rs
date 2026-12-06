//! Per-thread box-test counts and the shutdown report.

use core::cell::Cell;
use core::sync::atomic::{AtomicI64, Ordering::Relaxed};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use native_hook::Mode;
use native_hook::declines::{Class, Key, Table, Why};
use native_hook::stats::{FLUSH_CALLS, Lines, Totals};

#[derive(Clone, Copy)]
pub(crate) enum Outcome {
    Native,
    Declined(Reason),
    Compared { mismatch: bool },
    Unchecked,
}

#[derive(Clone, Copy)]
pub(crate) enum Reason {
    Fpcr,
    HostFloat,
    Volume,
    Box,
    Plane,
    KernelRange,
    KernelValue,
    KernelOther,
    KernelBoundary,
    Unknown,
}

const REASONS: [(Reason, &str, Class); 10] = [
    (Reason::Fpcr, "guest FPCR", Class::Call),
    (Reason::HostFloat, "host float mode", Class::Call),
    (Reason::Volume, "volume range", Class::Call),
    (Reason::Box, "box range", Class::Call),
    (Reason::Plane, "plane range", Class::Call),
    (Reason::KernelRange, "prefix range", Class::Kernel),
    (Reason::KernelValue, "value outside exactness class", Class::Kernel),
    (Reason::KernelOther, "other reason", Class::Kernel),
    (Reason::KernelBoundary, "FZ rounding boundary", Class::Kernel),
    (Reason::Unknown, "unknown decline reason", Class::Unexplained),
];

const NATIVE: usize = 0;
const COMPARED: usize = 1;
const MISMATCH: usize = 2;
const UNCHECKED: usize = 3;
const FIRST_REASON: usize = 4;
const COUNTS: usize = FIRST_REASON + REASONS.len();
static TOTALS: Totals<1, COUNTS> = Totals::new();
type Slots = [AtomicI64; COUNTS];
static LIVE: Mutex<Vec<Arc<Slots>>> = Mutex::new(Vec::new());

struct ThreadCounts {
    slots: Arc<Slots>,
    until_report: Cell<u32>,
}

fn live() -> MutexGuard<'static, Vec<Arc<Slots>>> {
    LIVE.lock().unwrap_or_else(PoisonError::into_inner)
}

impl ThreadCounts {
    fn new() -> Self {
        let slots = Arc::new([const { AtomicI64::new(0) }; COUNTS]);
        live().push(Arc::clone(&slots));
        Self { slots, until_report: Cell::new(FLUSH_CALLS) }
    }
}

impl Drop for ThreadCounts {
    fn drop(&mut self) {
        let mut live = live();
        for (i, slot) in self.slots.iter().enumerate() {
            TOTALS.add(0, i, slot.load(Relaxed));
        }
        live.retain(|slots| !Arc::ptr_eq(slots, &self.slots));
    }
}

thread_local! {
    static LOCAL: ThreadCounts = ThreadCounts::new();
}

pub(crate) fn first_report() -> bool {
    TOTALS.first_report()
}

#[inline]
pub(crate) fn count(mode: Mode, outcome: Outcome) {
    let slot = match outcome {
        Outcome::Native => NATIVE,
        Outcome::Declined(reason) => FIRST_REASON + reason as usize,
        Outcome::Compared { mismatch: false } => COMPARED,
        Outcome::Compared { mismatch: true } => MISMATCH,
        Outcome::Unchecked => UNCHECKED,
    };
    let due = LOCAL.with(|thread| {
        // Only this thread writes its slots. The shutdown thread can read them while the worker is still alive.
        let count = &thread.slots[slot];
        count.store(count.load(Relaxed) + 1, Relaxed);
        // Native mode reports at shutdown. Only check mode needs periodic progress and mismatch totals.
        if mode != Mode::Check {
            return false;
        }
        let remaining = thread.until_report.get() - 1;
        thread.until_report.set(if remaining == 0 { FLUSH_CALLS } else { remaining });
        remaining == 0
    });
    if due && TOTALS.log_due() {
        log_counts(mode);
    }
}

fn snapshot() -> [i64; COUNTS] {
    // A retiring worker moves its counts into TOTALS under this same lock, so each thread is counted once.
    let live = live();
    let mut sum = core::array::from_fn(|i| TOTALS.get(0, i));
    for slots in live.iter() {
        for (total, slot) in sum.iter_mut().zip(slots.iter()) {
            *total += slot.load(Relaxed);
        }
    }
    sum
}

fn log_counts(mode: Mode) -> Table {
    let total = snapshot();
    let checked = mode == Mode::Check;
    let keys: Vec<_> = REASONS
        .iter()
        .filter_map(|&(reason, what, cls)| {
            let calls = total[FIRST_REASON + reason as usize];
            (calls != 0).then_some(Key { why: Why { what, cls }, calls, records: calls, captured: 0 })
        })
        .collect();
    let declined = keys.iter().map(|key| key.calls).sum::<i64>();
    let (native, mismatch, unchecked) = (total[NATIVE], total[MISMATCH], total[UNCHECKED]);
    let compared = total[COMPARED] + mismatch;
    let calls = native + compared + unchecked + declined;
    let mode_name = if checked { "check" } else { "native" };
    let mut line = Lines::new(format!("visibility ({mode_name})"));
    line.push(&format!(" box test: calls {calls} (native {native}, declined {declined})"));
    line.end(&if checked {
        format!(", compared {compared}, not compared {}, MISMATCHES {mismatch}", declined + unchecked)
    } else {
        String::new()
    });
    Table { calls, records: calls, declined, lifted: declined, keys }
}

pub(crate) fn end(mode: Mode) {
    log_counts(mode).log("visibility declines box test");
}

#[cfg(test)]
pub(crate) fn reset() {
    TOTALS.reset();
    LOCAL.with(|thread| {
        for count in thread.slots.iter() {
            count.store(0, Relaxed);
        }
        thread.until_report.set(FLUSH_CALLS);
    });
}
