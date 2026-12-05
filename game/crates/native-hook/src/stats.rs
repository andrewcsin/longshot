//! The counts: a table of `P` pieces by `S` counts (an area's own two enums, as indices), each thread counting in its own
//! table and adding it to the totals every [`FLUSH_CALLS`] calls, the totals said in the log at most every 10 s, and
//! check mode's first mismatch said once.
//!
//! An area keeps a [`Totals`] in a `static` and a [`Local`] in a `thread_local!`, and writes its own line from the
//! totals ([`Lines`] packs it under the logger's limit):
//!
//! ```text
//! static TOTALS: Totals<PIECES, COUNTS> = Totals::new();
//! thread_local! {
//!     static LOCAL: RefCell<Local<PIECES, COUNTS>> = const { RefCell::new(Local::new()) };
//! }
//! ```

use core::sync::atomic::{AtomicBool, AtomicI64, Ordering::Relaxed};

/// The calls a thread counts before it adds its table to the totals.
pub const FLUSH_CALLS: u32 = 256;

/// The least time between two of the log's count lines, in ns.
pub const LOG_NS: i64 = 10_000_000_000;

/// The longest a count line is let grow before a part goes on the next line (the logger's limit is 1023 characters).
pub const LINE_MAX: usize = 990;

/// The run's totals: `P` pieces by `S` counts, the log's clock, and whether the first mismatch was said.
pub struct Totals<const P: usize, const S: usize> {
    total: [[AtomicI64; S]; P],
    last_log: AtomicI64,
    reported: AtomicBool,
}

impl<const P: usize, const S: usize> Totals<P, S> {
    /// All at zero, the clock not started.
    #[must_use]
    pub const fn new() -> Self {
        Self {
            total: [const { [const { AtomicI64::new(0) }; S] }; P],
            last_log: AtomicI64::new(0),
            reported: AtomicBool::new(false),
        }
    }

    /// The total of count `s` of piece `p`.
    #[must_use]
    pub fn get(&self, p: usize, s: usize) -> i64 {
        self.total[p][s].load(Relaxed)
    }

    /// `v` more of count `s` of piece `p`, in the totals at once (a mismatch, which is said when it is the first).
    pub fn add(&self, p: usize, s: usize, v: i64) {
        self.total[p][s].fetch_add(v, Relaxed);
    }

    /// Whether this is the run's first mismatch (`true` once): the one whose detail the log says.
    pub fn first_report(&self) -> bool {
        self.reported.compare_exchange(false, true, Relaxed, Relaxed).is_ok()
    }

    /// After a thread's table went into the totals: whether the log's line is due (10 s since the last; the first
    /// flush starts the clock and says nothing). One thread of those that ask at once is told it is.
    pub fn log_due(&self) -> bool {
        let now = host_sys::time::now_ns();
        let last = self.last_log.load(Relaxed);
        if last == 0 {
            // (the first flush starts the clock)
            let _ = self.last_log.compare_exchange(0, now, Relaxed, Relaxed);
            return false;
        }
        now - last >= LOG_NS && self.last_log.compare_exchange(last, now, Relaxed, Relaxed).is_ok()
    }

    /// The totals, the clock and the first-mismatch report back at zero (a test's).
    pub fn reset(&self) {
        for row in &self.total {
            for v in row {
                v.store(0, Relaxed);
            }
        }
        self.last_log.store(0, Relaxed);
        self.reported.store(false, Relaxed);
    }
}

impl<const P: usize, const S: usize> Default for Totals<P, S> {
    fn default() -> Self {
        Self::new()
    }
}

/// A thread's own table and its calls since it last went into the totals.
pub struct Local<const P: usize, const S: usize> {
    t: [[i64; S]; P],
    calls: u32,
}

impl<const P: usize, const S: usize> Local<P, S> {
    /// All at zero.
    #[must_use]
    pub const fn new() -> Self {
        Self { t: [[0; S]; P], calls: 0 }
    }

    /// `v` more of count `s` of piece `p`.
    pub fn count(&mut self, p: usize, s: usize, v: u64) {
        self.t[p][s] += v as i64;
    }

    /// A call ended: whether the table is due to go into the totals ([`FLUSH_CALLS`] calls since it last went).
    pub fn call_done(&mut self) -> bool {
        self.calls += 1;
        self.calls >= FLUSH_CALLS
    }

    /// The table into `totals`, and back at zero.
    pub fn flush(&mut self, totals: &Totals<P, S>) {
        for (p, row) in self.t.iter_mut().enumerate() {
            for (s, v) in row.iter_mut().enumerate() {
                if *v != 0 {
                    totals.total[p][s].fetch_add(*v, Relaxed);
                    *v = 0;
                }
            }
        }
        self.calls = 0;
    }

    /// Back at zero, nothing added (a test's).
    pub fn reset(&mut self) {
        self.t = [[0; S]; P];
        self.calls = 0;
    }
}

impl<const P: usize, const S: usize> Default for Local<P, S> {
    fn default() -> Self {
        Self::new()
    }
}

/// A count line in the making: a head (`<area> (<switch>=<value>)`), then whole parts joined by `;`, a part that would
/// take the line past [`LINE_MAX`] starting a new line with the same head.
pub struct Lines {
    head: String,
    line: String,
}

impl Lines {
    /// A line with its head alone.
    #[must_use]
    pub fn new(head: String) -> Self {
        Self { line: head.clone(), head }
    }

    /// A part added (` <piece>: calls ...`): the line said first, and a new one begun, when the part would take it
    /// past [`LINE_MAX`].
    pub fn push(&mut self, part: &str) {
        if self.line.len() > self.head.len() && self.line.len() + part.len() > LINE_MAX {
            host_sys::log::info(&self.line);
            self.line.clone_from(&self.head);
        }
        if self.line.len() > self.head.len() {
            self.line.push(';');
        }
        self.line += part;
    }

    /// The last line said, `tail` added to it as it is.
    pub fn end(mut self, tail: &str) {
        self.line += tail;
        host_sys::log::info(&self.line);
    }
}
