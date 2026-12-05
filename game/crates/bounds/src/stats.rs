//! Each worker writes its own counts. The registry keeps them readable through shutdown, including a worker's last call.
use super::{ERRORS, Error, PIECES};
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
const REASON: usize = 3;
type Counts = Totals<3, { REASON + ERRORS.len() }>;
static WORKERS: Mutex<Vec<Arc<Counts>>> = Mutex::new(Vec::new());
static CLOCK: Totals<0, 0> = Totals::new();
thread_local! {
    static COUNTS: Arc<Counts> = {
        let counts = Arc::new(Counts::new());
        WORKERS.lock().expect("bounds counts").push(Arc::clone(&counts));
        counts
    };
    static CALLS: Cell<u8> = const { Cell::new(0) };
}
pub fn call(id: usize, e: Option<Error>) {
    COUNTS.with(|t| t.add(id, e.map_or(ANSWER, |r| REASON + r as usize), 1));
    let n = CALLS.get().wrapping_add(1);
    CALLS.set(n);
    if n == 0 && CLOCK.log_due() {
        log(false);
    }
}
pub fn compare(id: usize, differs: bool) {
    COUNTS.with(|t| {
        t.add(id, COMPARED, 1);
        if differs {
            t.add(id, MISMATCH, 1);
        }
    });
}
pub fn log(final_counts: bool) {
    let workers = WORKERS.lock().expect("bounds counts");
    let mut line = Lines::new("bounds".to_owned());
    for piece in PIECES {
        let id = piece.slot;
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
                Error::NoLift => "lift unavailable",
            };
            table.keys.push(Key { why: Why { what, cls: Class::Call }, calls, records: calls, captured: 0 });
            table.declined += calls;
        }
        table.calls = sum(ANSWER) + table.declined;
        table.records = table.calls;
        table.lifted = table.declined;
        let name = piece.site.trim_start_matches("bounds.");
        line.push(&format!(
            " {name}: calls {} answered {} compared {} MISMATCHES {}",
            table.calls,
            sum(ANSWER),
            sum(COMPARED),
            sum(MISMATCH)
        ));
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
