//! Each worker writes its own counts. The registry keeps a live worker's readable through shutdown, including its last
//! call; a worker that exits folds its counts into the totals of exited workers and leaves the registry, so the registry
//! holds only the threads alive now.
use super::{ERRORS, Error, PIECES, ROTATION_COUNTER, placed};
use core::sync::atomic::{AtomicI64, Ordering::Relaxed};
use native_hook::{
    declines::{Class, Key, Table, Why},
    stats::{Lines, Totals},
};
use std::{
    cell::Cell,
    sync::{Arc, Mutex},
};
const ANSWER: usize = 0;
const COMPARED: usize = 1;
const MISMATCH: usize = 2;
const EXPECTED: usize = 3;
const REASON: usize = 4;
// Each cell has exactly one writer at a time: the thread which registered this table, or (the exited totals) whoever
// holds the registry's lock. Relaxed publication keeps the last partial batch visible even while that thread is idle.
#[derive(Default)]
struct Counts([[AtomicI64; REASON + ERRORS.len()]; 3]);
impl Counts {
    const fn new() -> Self {
        Self([const { [const { AtomicI64::new(0) }; REASON + ERRORS.len()] }; 3])
    }
    fn get(&self, piece: usize, count: usize) -> i64 {
        self.0[piece][count].load(Relaxed)
    }
    fn add(&self, piece: usize, count: usize, delta: i64) {
        let cell = &self.0[piece][count];
        cell.store(cell.load(Relaxed).wrapping_add(delta), Relaxed);
    }
}
/// The live workers' counts, and the exited workers' summed. Both are changed only under this lock when a worker
/// starts or exits, so a reader holding it counts every call once.
struct Registry {
    live: Vec<Arc<Counts>>,
    exited: Counts,
}
impl Registry {
    fn sum(&self, piece: usize, count: usize) -> i64 {
        self.live.iter().map(|t| t.get(piece, count)).fold(self.exited.get(piece, count), i64::wrapping_add)
    }
}
static WORKERS: Mutex<Registry> = Mutex::new(Registry { live: Vec::new(), exited: Counts::new() });
static CLOCK: Totals<0, 0> = Totals::new();
fn registry() -> std::sync::MutexGuard<'static, Registry> {
    WORKERS.lock().expect("bounds counts")
}
/// A worker's counts, registered on its first call; dropped when its thread exits, which moves them to `exited`.
struct Worker {
    counts: Arc<Counts>,
    calls: Cell<u8>,
}
impl Drop for Worker {
    fn drop(&mut self) {
        let mut workers = registry();
        workers.live.retain(|t| !Arc::ptr_eq(t, &self.counts));
        for (piece, row) in self.counts.0.iter().enumerate() {
            for (count, cell) in row.iter().enumerate() {
                workers.exited.add(piece, count, cell.load(Relaxed));
            }
        }
    }
}
thread_local! {
    static COUNTS: Worker = {
        let counts = Arc::new(Counts::default());
        registry().live.push(Arc::clone(&counts));
        Worker { counts, calls: Cell::new(0) }
    };
}
/// `f` on this thread's counts; on the exited totals, under the lock, once its thread's counts are gone (a call made
/// while the thread exits).
fn with_counts<R>(f: impl Fn(&Counts) -> R) -> R {
    COUNTS.try_with(|w| f(&w.counts)).unwrap_or_else(|_| f(&registry().exited))
}
pub fn call(id: usize, e: Option<Error>) {
    with_counts(|t| t.add(id, e.map_or(ANSWER, |r| REASON + r as usize), 1));
    let periodic = COUNTS
        .try_with(|w| {
            let n = w.calls.get().wrapping_add(1);
            w.calls.set(n);
            n == 0
        })
        .unwrap_or(false);
    if periodic && CLOCK.log_due() {
        log(false);
    }
}
pub fn compare(id: usize, differs: bool) {
    with_counts(|t| {
        t.add(id, COMPARED, 1);
        if differs {
            t.add(id, MISMATCH, 1);
        }
    });
}
#[cfg(feature = "rotation")]
pub fn expect_exit(id: usize) {
    with_counts(|t| t.add(id, EXPECTED, 1));
}
pub fn log(final_counts: bool) {
    let workers = registry();
    let mut line = Lines::new("bounds".to_owned());
    let rotation = cfg!(feature = "rotation").then_some(ROTATION_COUNTER);
    // Only the wired pieces: an unwired piece is never called.
    for (id, site) in PIECES.iter().map(|p| (p.slot, p.site)).chain(rotation).filter(|&(_, site)| placed(site)) {
        let sum = |s| workers.sum(id, s);
        let mut table = Table::default();
        for error in ERRORS {
            let calls = sum(REASON + error as usize);
            if calls == 0 {
                continue;
            }
            let what = match error {
                Error::Gate => "FPCR",
                Error::Range => "range",
                Error::Image => "image output",
                Error::Alias => "alias",
                Error::ClassFunction => "class function",
                Error::PerVertex => "per-vertex",
                Error::Float => "float class",
                Error::Nan => "nan",
                Error::Path => "math path",
                Error::Other => "other",
                Error::Patch => "patched or unknown code",
                Error::NoLift => "lift unavailable",
            };
            table.keys.push(Key { why: Why { what, cls: Class::Call }, calls, records: calls, captured: 0 });
            table.declined += calls;
        }
        table.calls = sum(ANSWER) + table.declined;
        table.records = table.calls;
        table.lifted = table.declined;
        let name = site.trim_start_matches("bounds.");
        let mut counts = format!(
            " {name}: calls {} answered {} compared {} MISMATCHES {}",
            table.calls,
            sum(ANSWER),
            sum(COMPARED),
            sum(MISMATCH)
        );
        if id == ROTATION_COUNTER.0 {
            use std::fmt::Write as _;
            write!(counts, " not compared {}", sum(EXPECTED) - sum(COMPARED)).expect("write to a string");
        }
        line.push(&counts);
        if final_counts {
            table.log(&format!("bounds declines {name}"));
        }
    }
    line.end("");
}

#[cfg(test)]
pub fn test_counts(id: usize) -> (i64, i64) {
    let ws = registry();
    (ws.sum(id, ANSWER), ws.sum(id, REASON + Error::Gate as usize))
}

/// The registry's live workers now.
#[cfg(test)]
pub fn test_live_workers() -> usize {
    registry().live.len()
}

/// This thread's counts, as an address [`test_registered`] knows.
#[cfg(test)]
pub fn test_own_counts() -> usize {
    COUNTS.with(|w| Arc::as_ptr(&w.counts) as usize)
}

/// Whether the registry holds the counts at `counts` ([`test_own_counts`]).
#[cfg(test)]
pub fn test_registered(counts: usize) -> bool {
    registry().live.iter().any(|t| Arc::as_ptr(t) as usize == counts)
}

#[cfg(all(test, feature = "rotation"))]
pub fn rotation_checks() -> [i64; 3] {
    let workers = registry();
    [EXPECTED, COMPARED, MISMATCH].map(|k| workers.sum(ROTATION_COUNTER.0, k))
}
