//! The counts and the log: per piece, the calls, those answered natively (and of those, the reverb's no-ops and the
//! calls under flush-to-zero), those left to the lifted code and why, and in check mode the calls compared, not
//! compared and the mismatches.
//!
//! Each thread counts its calls in its own table (`native_hook::stats::Local`) and adds it to the run's totals every 256
//! calls and when the thread ends, with no lock: the game's threads never wait on one another to count. A table goes
//! into the totals between two calls, so it carries whole calls (calls = native + lifted; native = compared + not
//! compared in check mode); a reader may meet one half added. A mismatch goes into the totals at once. A snapshot is the
//! totals, the calling thread's own table added first; the lines are written from one snapshot, so the close has every
//! mismatch and every call of the threads that ended, and leaves out at most 255 other calls of each worker still
//! running. The totals go to the log at most every 10 s (asked when a thread adds its table), as an
//! `fx (HOS_NATIVE_FX=...) <piece>: calls ...; ...` line, and again at the close, with an `fx declines <piece>: ...`
//! line a piece that puts every call left to the lifted code down to its reason (`native_hook::stats` and
//! `native_hook::declines`: the thread's table, the totals, the log's clock, the first-mismatch flag, the lines'
//! packing and form).

use core::cell::RefCell;

use native_hook::declines::{Class, Key, Table, Why};
use native_hook::stats::{Lines, Local, Totals};

use crate::ffi::REVERB_WHY;

/// A piece, as the counts and the log name it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Piece {
    Reverb,
    Emitter,
    Angle,
}

pub(crate) const PIECES: usize = 3;

impl Piece {
    pub const WIRED: [Piece; 2] = [Piece::Emitter, Piece::Angle];

    #[cfg(test)]
    pub const ALL: [Piece; PIECES] = [Piece::Reverb, Piece::Emitter, Piece::Angle];

    /// As the log names it: the piece and its game routine.
    pub fn name(self) -> &'static str {
        ["reverb f_8372a5a0", "emitter axes f_8012ba70", "angle fraction f_806fe5f0"][self as usize]
    }
}

/// What is counted of a piece: the calls and their outcomes, then a count a reason (see [`Reason`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum S {
    /// Calls.
    Calls,
    /// Calls answered natively.
    Native,
    /// Of those: the reverb's calls that do nothing (an effect off, a channel count or a count it ignores).
    Noop,
    /// Of those: calls under flush-to-zero (FPCR.FZ, as the game's worker threads run).
    Fz,
    /// Calls left to the lifted code (each put down to a reason).
    Lifted,
    /// Check mode: calls compared.
    Checked,
    /// Check mode: calls answered but not compared (the lifted routine could not be run from the hook).
    Unchecked,
    /// Check mode: calls whose results differed.
    Mismatch,
}

/// Why a call was left to the lifted code: the hook's own reasons, then the kernel's.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Reason {
    /// The float-mode gate: FPCR other than its default but FZ.
    Gate,
    /// `HOS_AB`'s side 1, which runs the switch off.
    Ab,
    /// An input, an output or the routine's frame outside the guest window, or a byte the routine reads that cannot be
    /// read now.
    Memory,
    /// Inputs and outputs that overlap, or lie in the routine's own frame.
    Overlap,
    /// An output in the game's image.
    Image,
    /// The reverb: more than 4096 samples.
    Count,
    /// The reverb: a delay line's length or place outside what the kernel takes, or a line not at the window's bias.
    Line,
    /// The reverb: a sample buffer or a delay line not at a 4-byte boundary (the kernel reads them as 32-bit words).
    Align,
    /// The angle fraction: an axis number above 2.
    Axis,
    /// A trigger kernel declined a call with a NaN or an infinity among its inputs.
    NonFinite,
    /// The piece's code is not known to be the game's own: an ExeFS patch of the build writes a byte of it, or the build
    /// published no patch ranges (`native_hook::Stock`). The translated code runs, patched or not.
    Patched,
    /// The reverb kernel's reason, by its lowest bit.
    Kernel(u32),
    /// A trigger kernel declined a call otherwise (outside its ordinary domain: a subnormal or out-of-range value, a
    /// singular frame).
    Declined,
}

const NAMED: usize = 8;
/// The hook's reasons, then one a reverb kernel bit, then the trigger kernels' decline.
const HOOK: usize = 11;
const REASONS: usize = HOOK + REVERB_WHY.len() + 1;
const COUNTS: usize = NAMED + REASONS;

impl Reason {
    fn slot(self) -> usize {
        NAMED
            + match self {
                Reason::Gate => 0,
                Reason::Ab => 1,
                Reason::Memory => 2,
                Reason::Overlap => 3,
                Reason::Image => 4,
                Reason::Count => 5,
                Reason::Line => 6,
                Reason::Align => 7,
                Reason::Axis => 8,
                Reason::NonFinite => 9,
                Reason::Patched => 10,
                Reason::Kernel(bits) => HOOK + (bits.trailing_zeros() as usize).min(REVERB_WHY.len() - 1),
                Reason::Declined => HOOK + REVERB_WHY.len(),
            }
    }

    fn why(slot: usize) -> Why {
        let (what, cls) = match slot - NAMED {
            0 => ("gate: FPCR", Class::Call),
            1 => ("HOS_AB: the switch's side off", Class::Call),
            2 => ("memory: outside the window or not readable", Class::Call),
            3 => ("memory: inputs and outputs overlap, or meet the routine's frame", Class::Call),
            4 => ("memory: an output in the game's image", Class::Call),
            5 => ("call: more than 4096 samples", Class::Call),
            6 => ("call: a delay line's length or place", Class::Call),
            7 => ("call: a buffer or a line not 4-byte aligned", Class::Call),
            8 => ("call: an axis number above 2", Class::Call),
            9 => ("kernel: a NaN or an infinity among the inputs", Class::Kernel),
            10 => ("code: patched or unknown code", Class::Call),
            k if k - HOOK < REVERB_WHY.len() => (REVERB_WHY[k - HOOK], Class::Kernel),
            _ => ("kernel: outside its ordinary domain", Class::Kernel),
        };
        Why { what, cls }
    }
}

/// The run's totals, the log's clock and the first-mismatch flag.
static TOTALS: Totals<PIECES, COUNTS> = Totals::new();

/// Every count of every piece.
type Counts = [[i64; COUNTS]; PIECES];

/// (the tests': counts a thread made before the last reset go nowhere when the thread ends late, after the test that
/// made them let go of its lock)
#[cfg(test)]
static EPOCH: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);

/// A thread's own table: its counts since it last went into the totals, which it adds there every 256 calls and when
/// the thread ends, without a lock.
struct Mine {
    t: RefCell<Local<PIECES, COUNTS>>,
    #[cfg(test)]
    epoch: core::cell::Cell<u64>,
}

impl Mine {
    /// `f` on the table (in the tests, the table marked with the current reset's number).
    fn with<R>(&self, f: impl FnOnce(&mut Local<PIECES, COUNTS>) -> R) -> R {
        #[cfg(test)]
        self.epoch.set(EPOCH.load(core::sync::atomic::Ordering::Relaxed));
        f(&mut self.t.borrow_mut())
    }
}

impl Drop for Mine {
    fn drop(&mut self) {
        #[cfg(test)]
        if self.epoch.get() != EPOCH.load(core::sync::atomic::Ordering::Relaxed) {
            return;
        }
        self.t.get_mut().flush(&TOTALS);
    }
}

thread_local! {
    static MINE: Mine = const {
        Mine {
            t: RefCell::new(Local::new()),
            #[cfg(test)]
            epoch: core::cell::Cell::new(0),
        }
    };
}

/// `v` more of count `slot` of piece `k`, in this thread's table (a call during the thread's teardown, after its table
/// went, is not counted).
fn add(k: Piece, slot: usize, v: i64) {
    let _ = MINE.try_with(|m| m.with(|t| t.count(k as usize, slot, v as u64)));
}

/// `v` more of `s` for piece `k`.
pub(crate) fn count(k: Piece, s: S, v: i64) {
    add(k, s as usize, v);
}

/// A call of piece `k` left to the lifted code, for reason `r`.
pub(crate) fn lifted(k: Piece, r: Reason) {
    add(k, S::Lifted as usize, 1);
    add(k, r.slot(), 1);
}

/// An ordinary trigger call's counts, in one go, then the call ended ([`call_done`]).
pub(crate) fn trigger_done(k: Piece, result: Result<(), Reason>, fz: u32) {
    let due = MINE
        .try_with(|m| {
            m.with(|t| {
                let k = k as usize;
                t.count(k, S::Calls as usize, 1);
                match result {
                    Ok(()) => {
                        t.count(k, S::Native as usize, 1);
                        t.count(k, S::Fz as usize, u64::from(fz));
                    }
                    Err(r) => {
                        t.count(k, S::Lifted as usize, 1);
                        t.count(k, r.slot(), 1);
                    }
                }
                t.call_done()
            })
        })
        .unwrap_or(false);
    if due {
        flush();
    }
}

/// A call ended: every 256 calls of the thread, its table into the totals, and the log's line when 10 s have passed.
pub(crate) fn call_done() {
    if MINE.try_with(|m| m.with(Local::call_done)).unwrap_or(false) {
        flush();
    }
}

/// This thread's table into the totals, and the log's line if it is due.
#[cold]
fn flush() {
    let _ = MINE.try_with(|m| m.with(|t| t.flush(&TOTALS)));
    if TOTALS.log_due() {
        log_line(&snapshot());
    }
}

/// Every count as it stands: the totals, the calling thread's own table added to them first. Another thread's calls
/// since its table last went in (at most 255) are not in it yet.
fn snapshot() -> Counts {
    let _ = MINE.try_with(|m| m.with(|t| t.flush(&TOTALS)));
    core::array::from_fn(|k| core::array::from_fn(|s| TOTALS.get(k, s)))
}

/// The totals of piece `k`.
#[cfg(test)]
pub(crate) fn total(k: Piece, s: S) -> i64 {
    snapshot()[k as usize][s as usize]
}

/// The totals of piece `k` put down to reason `r`.
#[cfg(test)]
pub(crate) fn total_why(k: Piece, r: Reason) -> i64 {
    snapshot()[k as usize][r.slot()]
}

/// The log's line (or lines: each holds whole pieces and stays under the logger's 1023 characters), from `t`.
fn log_line(t: &Counts) {
    let check = crate::mode() == crate::Mode::Check;
    let mut lines = Lines::new(format!("fx (HOS_NATIVE_FX={})", if check { "check" } else { "1" }));
    let mut mism = 0;
    for k in Piece::WIRED {
        let s = |x: S| t[k as usize][x as usize];
        mism += s(S::Mismatch);
        let mut part = format!(" {}: calls {}, native {}", k.name(), s(S::Calls), s(S::Native));
        part += &format!(", under FZ {}, lifted {}", s(S::Fz), s(S::Lifted));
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

/// Piece `k`'s calls and its reasons, from `t` (a call is one record).
fn table(t: &Counts, k: Piece) -> Table {
    let row = &t[k as usize];
    let (calls, lifted) = (row[S::Calls as usize], row[S::Lifted as usize]);
    let keys = (NAMED..COUNTS)
        .filter(|&slot| row[slot] > 0)
        .map(|slot| Key { why: Reason::why(slot), calls: row[slot], records: row[slot], captured: 0 })
        .collect();
    Table { calls, declined: lifted, records: calls, lifted, keys }
}

/// At the close: the count line and a declines line a piece, all from one snapshot.
pub(crate) fn end() {
    let t = snapshot();
    log_line(&t);
    for k in Piece::WIRED {
        table(&t, k).log(&format!("fx declines {}", k.name()));
    }
}

/// Check mode: a call of piece `k` whose results differed: counted in the totals at once (so the close has every one,
/// a worker's still running too), and the first of the run said in the log (`what`: where).
pub(crate) fn mismatch(k: Piece, what: &str) {
    TOTALS.add(k as usize, S::Mismatch as usize, 1);
    if TOTALS.first_report() {
        host_sys::log::info(&format!("fx: MISMATCH (the first) in {}: {what}", k.name()));
    }
}

/// Every count, the clock and the first-mismatch report back at zero (a test's: no other thread counting).
#[cfg(test)]
pub(crate) fn reset() {
    EPOCH.fetch_add(1, core::sync::atomic::Ordering::Relaxed);
    let _ = MINE.try_with(|m| m.with(Local::reset));
    TOTALS.reset();
}
