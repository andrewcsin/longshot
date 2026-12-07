use std::cell::RefCell;

use native_hook::{
    Mode,
    declines::{Class, Key, Table, Why},
    stats::{Lines, Local, Totals},
};

use crate::{Group, Piece, enabled_groups};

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
    Patched,
}

impl Decline {
    const ALL: [Self; 10] = [
        Self::FloatControl,
        Self::Range,
        Self::Image,
        Self::Kernel,
        Self::CheckUnavailable,
        Self::Count,
        Self::Alias,
        Self::Narrow,
        Self::UnitValue,
        Self::Patched,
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
            Self::Patched => "patched or unknown code",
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

// Each thread counts in its own table and adds it to TOTALS every 256 calls and when it exits, without a lock.
// A mismatch goes into TOTALS at once, so the summary has every one even from a worker still running at shutdown.
struct ThreadCounts(RefCell<Local<{ Piece::COUNT }, COUNTS>>);

impl ThreadCounts {
    /// One more of `bucket`, and whether the table is due to go into the totals.
    fn count(&self, piece: Piece, bucket: usize) -> bool {
        let mut local = self.0.borrow_mut();
        local.count(piece as usize, bucket, 1);
        local.call_done()
    }

    fn add(&self, piece: Piece, bucket: usize, amount: u64) {
        self.0.borrow_mut().count(piece as usize, bucket, amount);
    }
}

impl Drop for ThreadCounts {
    fn drop(&mut self) {
        self.0.get_mut().flush(&TOTALS);
    }
}

thread_local! {
    static LOCAL: ThreadCounts = const { ThreadCounts(RefCell::new(Local::new())) };
}

#[inline]
pub(crate) fn leaf_answer(piece: Piece) {
    if LOCAL.with(|local| local.count(piece, ANSWERED)) {
        flush();
    }
}

#[cold]
fn flush() {
    LOCAL.with(|local| local.0.borrow_mut().flush(&TOTALS));
    if TOTALS.log_due() {
        log(&snapshot(), &enabled_groups().collect::<Vec<_>>());
    }
}

pub(crate) fn call(piece: Piece, result: Result<(), Decline>, compared: bool, mismatch: bool) {
    let bucket = match result {
        Err(why) => FIRST_REASON + why as usize,
        Ok(()) if mismatch => MISMATCH,
        Ok(()) if compared => COMPARED,
        Ok(()) => ANSWERED,
    };
    let due = if bucket == MISMATCH {
        TOTALS.add(piece as usize, MISMATCH, 1);
        LOCAL.with(|local| local.0.borrow_mut().call_done())
    } else {
        LOCAL.with(|local| local.count(piece, bucket))
    };
    if due {
        flush();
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
    LOCAL.with(|local| local.add(Piece::Damping, LOOP_COMPARED, 1));
    if mismatch {
        damping_frame_mismatch();
    }
}

pub(crate) fn damping_frame_mismatch() {
    TOTALS.add(Piece::Damping as usize, LOOP_MISMATCH, 1);
}

#[cfg(test)]
pub(crate) fn damping_check_counts() -> [i64; 5] {
    let row = snapshot()[Piece::Damping as usize];
    [row[PARTICLES], row[COVERED], row[LOOP_COMPARED], row[PREDICTED] - row[LOOP_COMPARED], row[LOOP_MISMATCH]]
}

// The totals, the calling thread's own counts added first.
fn snapshot() -> Counts {
    // (try_with: a thread whose table is already gone added it to the totals as it went)
    let _ = LOCAL.try_with(|local| local.0.borrow_mut().flush(&TOTALS));
    core::array::from_fn(|piece| core::array::from_fn(|count| TOTALS.get(piece, count)))
}

fn log(counts: &Counts, groups: &[&Group]) {
    let mode = if crate::mode() == Mode::Check { "check" } else { "1" };
    let mut lines = Lines::new(format!("glue (HOS_NATIVE_GLUE={mode})"));
    for group in groups {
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
    report(&enabled_groups().collect::<Vec<_>>());
}

/// The run's totals as `end` reports them, for every geometry piece as if it were wired (none is: the tests drive the
/// unwired entries' hooks directly).
#[cfg(test)]
pub(crate) fn end_as_wired() {
    let geometry = crate::GROUPS.iter().filter(|group| !matches!(group.piece, Piece::Damping)).collect::<Vec<_>>();
    report(&geometry);
}

fn report(groups: &[&Group]) {
    let counts = snapshot();
    log(&counts, groups);
    for group in groups {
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
    LOCAL.with(|local| local.0.borrow_mut().reset());
    TOTALS.reset();
}

/// The calling thread's table emptied, the totals kept (a test's, as it ends: what its thread counted is not added to
/// the next test's totals when the thread exits).
#[cfg(test)]
pub(crate) fn reset_thread() {
    let _ = LOCAL.try_with(|local| local.0.borrow_mut().reset());
}
