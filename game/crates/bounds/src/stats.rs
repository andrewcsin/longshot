//! Each worker writes its own counts. The registry keeps them readable through shutdown, including a worker's last call.
use super::{ERRORS, Error, PIECES, ROTATION_COUNTER};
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
// Each cell has exactly one writer, the thread which registered this table.
// Relaxed publication keeps the last partial batch visible even while that thread is idle.
#[derive(Default)]
struct Counts([[AtomicI64; REASON + ERRORS.len()]; 3]);
impl Counts {
    fn get(&self, piece: usize, count: usize) -> i64 {
        self.0[piece][count].load(Relaxed)
    }
    fn add(&self, piece: usize, count: usize, delta: i64) {
        let cell = &self.0[piece][count];
        cell.store(cell.load(Relaxed).wrapping_add(delta), Relaxed);
    }
}
static WORKERS: Mutex<Vec<Arc<Counts>>> = Mutex::new(Vec::new());
static CLOCK: Totals<0, 0> = Totals::new();
thread_local! {
    static COUNTS: (Arc<Counts>,Cell<u8>) = {
        let counts = Arc::new(Counts::default());
        WORKERS.lock().expect("bounds counts").push(Arc::clone(&counts));
        (counts,Cell::new(0))
    };
}
pub fn call(id: usize, e: Option<Error>) {
    let periodic = COUNTS.with(|(t, calls)| {
        t.add(id, e.map_or(ANSWER, |r| REASON + r as usize), 1);
        let n = calls.get().wrapping_add(1);
        calls.set(n);
        n == 0
    });
    if periodic && CLOCK.log_due() {
        log(false);
    }
}
pub fn compare(id: usize, differs: bool) {
    COUNTS.with(|(t, _)| {
        t.add(id, COMPARED, 1);
        if differs {
            t.add(id, MISMATCH, 1);
        }
    });
}
#[cfg(feature = "rotation")]
pub fn expect_exit(id: usize) {
    COUNTS.with(|(t, _)| t.add(id, EXPECTED, 1));
}
pub fn log(final_counts: bool) {
    let workers = WORKERS.lock().expect("bounds counts");
    let mut line = Lines::new("bounds".to_owned());
    let rotation = cfg!(feature = "rotation").then_some(ROTATION_COUNTER);
    for (id, site) in PIECES.iter().map(|p| (p.slot, p.site)).chain(rotation) {
        let sum = |s| workers.iter().map(|t| t.get(id, s)).sum::<i64>();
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
    let ws = WORKERS.lock().unwrap();
    (ws.iter().map(|w| w.get(id, ANSWER)).sum(), ws.iter().map(|w| w.get(id, REASON + Error::Gate as usize)).sum())
}

#[cfg(all(test, feature = "rotation"))]
pub fn rotation_checks() -> [i64; 3] {
    let workers = WORKERS.lock().unwrap();
    [EXPECTED, COMPARED, MISMATCH].map(|k| workers.iter().map(|w| w.get(ROTATION_COUNTER.0, k)).sum())
}
