use std::{
    cell::Cell,
    sync::{
        Arc, Mutex, MutexGuard,
        atomic::{AtomicU64, Ordering::Relaxed},
    },
};

use native_hook::{
    Mode,
    declines::{Class, Key, Table, Why},
    stats::{FLUSH_CALLS, Lines, Local, Totals},
};

use crate::{Piece, enabled_groups};

#[derive(Clone, Copy)]
pub(crate) enum Decline {
    FloatControl,
    Range,
    Image,
    Kernel,
    CheckUnavailable,
    Count,
    Alias,
    Narrow,
    UnitValue,
}

impl Decline {
    const ALL: [Self; 9] = [
        Self::FloatControl,
        Self::Range,
        Self::Image,
        Self::Kernel,
        Self::CheckUnavailable,
        Self::Count,
        Self::Alias,
        Self::Narrow,
        Self::UnitValue,
    ];

    fn why(self) -> Why {
        let what = match self {
            Self::FloatControl => "FPCR",
            Self::Range => "guest range",
            Self::Image => "output in the game image",
            Self::Kernel => "outside the kernel's exact class",
            Self::CheckUnavailable => "check unavailable",
            Self::Count => "particle count",
            Self::Alias => "overlapping records or stack",
            Self::Narrow => "flush-to-zero rounding boundary",
            Self::UnitValue => "damping unit value differs from one",
        };
        let cls = if matches!(self, Self::Kernel | Self::Narrow) { Class::Kernel } else { Class::Call };
        Why { what, cls }
    }
}

const ANSWERED: usize = 0;
const COMPARED: usize = 1;
const MISMATCH: usize = 2;
const FIRST_REASON: usize = 3;
const AFTER_REASONS: usize = FIRST_REASON + Decline::ALL.len();
const PARTICLES: usize = AFTER_REASONS;
const PREDICTED: usize = AFTER_REASONS + 1;
const LOOP_COMPARED: usize = AFTER_REASONS + 2;
const LOOP_MISMATCH: usize = AFTER_REASONS + 3;
const COVERED: usize = AFTER_REASONS + 4;
const COUNTS: usize = AFTER_REASONS + 5;
type Counts = [[i64; COUNTS]; Piece::COUNT];
static TOTALS: Totals<{ Piece::COUNT }, COUNTS> = Totals::new();

// The close thread can report workers that are still alive. A worker is the only writer of its pending
// counts. The registry lock orders transfers to TOTALS with a snapshot of the pending counts.
#[derive(Default)]
struct Pending([[AtomicU64; COUNTS]; Piece::COUNT]);

static WORKERS: Mutex<Vec<Arc<Pending>>> = Mutex::new(Vec::new());

fn workers() -> MutexGuard<'static, Vec<Arc<Pending>>> {
    WORKERS.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

struct ThreadCounts {
    pending: Arc<Pending>,
    calls: Cell<u32>,
}

impl ThreadCounts {
    fn new() -> Self {
        let pending = Arc::new(Pending::default());
        workers().push(Arc::clone(&pending));
        Self { pending, calls: Cell::new(0) }
    }

    fn transfer(&self) {
        let mut local = Local::new();
        for (piece, row) in self.pending.0.iter().enumerate() {
            for (count, pending) in row.iter().enumerate() {
                let value = pending.load(Relaxed);
                pending.store(0, Relaxed);
                local.count(piece, count, value);
            }
        }
        local.flush(&TOTALS);
        self.calls.set(0);
    }

    fn add(&self, piece: Piece, bucket: usize, amount: u64) {
        let count = &self.pending.0[piece as usize][bucket];
        count.store(count.load(Relaxed) + amount, Relaxed);
    }

    fn count(&self, piece: Piece, bucket: usize) -> bool {
        self.add(piece, bucket, 1);
        let calls = self.calls.get() + 1;
        self.calls.set(calls);
        if calls < FLUSH_CALLS {
            return false;
        }
        let _workers = workers();
        self.transfer();
        true
    }
}

impl Drop for ThreadCounts {
    fn drop(&mut self) {
        let mut workers = workers();
        self.transfer();
        workers.retain(|pending| !Arc::ptr_eq(pending, &self.pending));
    }
}

thread_local! {
    static LOCAL: ThreadCounts = ThreadCounts::new();
}

#[inline]
pub(crate) fn leaf_answer(piece: Piece) {
    let pending = LOCAL.with(|local| {
        let count = &local.pending.0[piece as usize][ANSWERED];
        let next = count.load(Relaxed) + 1;
        count.store(next, Relaxed);
        next
    });
    // Snapshots already include the live worker's pending counts. Transfer at thread exit or
    // during the regular flush for declines and check-mode calls.
    if pending.is_multiple_of(u64::from(FLUSH_CALLS)) {
        log_if_due();
    }
}

#[cold]
fn log_if_due() {
    if TOTALS.log_due() {
        log(&snapshot());
    }
}

pub(crate) fn call(piece: Piece, result: Result<(), Decline>, compared: bool, mismatch: bool) {
    let bucket = match result {
        Err(why) => FIRST_REASON + why as usize,
        Ok(()) if mismatch => MISMATCH,
        Ok(()) if compared => COMPARED,
        Ok(()) => ANSWERED,
    };
    let flushed = LOCAL.with(|local| local.count(piece, bucket));
    if flushed && TOTALS.log_due() {
        log(&snapshot());
    }
}

pub(crate) fn damping_answer(particles: u32, check: bool) {
    LOCAL.with(|local| {
        local.add(Piece::Damping, PARTICLES, u64::from(particles));
        if check {
            local.add(Piece::Damping, PREDICTED, 1);
        }
    });
}

pub(crate) fn damping_covered() {
    LOCAL.with(|local| local.add(Piece::Damping, COVERED, 1));
}

pub(crate) fn damping_compared(mismatch: bool) {
    LOCAL.with(|local| {
        local.add(Piece::Damping, LOOP_COMPARED, 1);
        local.add(Piece::Damping, LOOP_MISMATCH, u64::from(mismatch));
    });
}

pub(crate) fn damping_frame_mismatch() {
    LOCAL.with(|local| local.add(Piece::Damping, LOOP_MISMATCH, 1));
}

#[cfg(test)]
pub(crate) fn damping_check_counts() -> [i64; 5] {
    let row = snapshot()[Piece::Damping as usize];
    [row[PARTICLES], row[COVERED], row[LOOP_COMPARED], row[PREDICTED] - row[LOOP_COMPARED], row[LOOP_MISMATCH]]
}

fn snapshot() -> Counts {
    let workers = workers();
    let mut counts = core::array::from_fn(|piece| core::array::from_fn(|count| TOTALS.get(piece, count)));
    for worker in workers.iter() {
        for (row, pending) in counts.iter_mut().zip(&worker.0) {
            for (total, count) in row.iter_mut().zip(pending) {
                *total += count.load(Relaxed) as i64;
            }
        }
    }
    counts
}

fn log(counts: &Counts) {
    let mode = if crate::mode() == Mode::Check { "check" } else { "1" };
    let mut lines = Lines::new(format!("glue (HOS_NATIVE_GLUE={mode})"));
    for group in enabled_groups() {
        let piece = group.piece;
        let row = &counts[piece as usize];
        let answered = row[..FIRST_REASON].iter().sum::<i64>();
        let declined = row[FIRST_REASON..AFTER_REASONS].iter().sum::<i64>();
        let mut part = format!(
            " {}: calls {}, answered {}, declined {}",
            piece.name(),
            answered + declined + row[COVERED],
            answered,
            declined
        );
        if matches!(piece, Piece::Damping) {
            part.push_str(&format!(", particles answered {}", row[PARTICLES]));
            if mode == "check" {
                part.push_str(&format!(
                    ", covered {}, compared {}, not compared {}, mismatches {}",
                    row[COVERED],
                    row[LOOP_COMPARED],
                    (row[PREDICTED] - row[LOOP_COMPARED]).max(0),
                    row[LOOP_MISMATCH]
                ));
            }
        } else if mode == "check" {
            part.push_str(&format!(", compared {}, mismatches {}", row[COMPARED] + row[MISMATCH], row[MISMATCH]));
        }
        lines.push(&part);
    }
    lines.end("");
}

pub(crate) fn end() {
    let counts = snapshot();
    log(&counts);
    for group in enabled_groups() {
        let piece = group.piece;
        let row = &counts[piece as usize];
        let mut table = Table::default();
        for why in Decline::ALL {
            let calls = row[FIRST_REASON + why as usize];
            if calls != 0 {
                table.declined += calls;
                table.keys.push(Key { why: why.why(), calls, records: calls, captured: 0 });
            }
        }
        table.calls = table.declined + row[..FIRST_REASON].iter().sum::<i64>();
        table.records = table.calls;
        table.lifted = table.declined;
        table.log(&format!("glue declines {}", piece.name()));
    }
}

#[cfg(test)]
pub(crate) fn reset() {
    LOCAL.with(|local| {
        let _workers = workers();
        local.transfer();
    });
    TOTALS.reset();
}
