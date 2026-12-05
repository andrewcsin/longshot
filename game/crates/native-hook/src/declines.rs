//! Why records run lifted: each call a kernel does not finish put down to one reason, counted per piece with the records
//! it leaves to the lifted code, and said in the log by records.
//!
//! An area keeps a [`Table`] a piece (behind its own lock, made when its declines switch is on) and the reason the
//! current call's answer noted ([`Noted`], in a `thread_local!` of its own). A reason is the kernel's own for stopping
//! (its result's `why`), or the whole call's (the float-mode gate, memory, an overlap, the count, an entry value). A
//! piece's line: `<head>: calls C (declined D), records R, lifted L (P %); <what> <how>: calls c, records r (p % of the
//! piece's records); ...` (by records, as many as two lines hold).

/// How a reason was found.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Class {
    /// The whole call (gate, memory, overlap, count; `what` says which).
    Call,
    /// A kernel's own reason for stopping (`what` says which).
    Kernel,
    /// The kernel stopped, and no reason was noted (a fault).
    Unexplained,
    /// The piece's reasons past what its table holds.
    Other,
}

impl Class {
    fn name(self) -> &'static str {
        match self {
            Class::Call => "call",
            Class::Kernel => "(kernel)",
            Class::Unexplained => "unexplained",
            Class::Other => "order",
        }
    }
}

/// A reason: what, and how it was found.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Why {
    /// What it is, as the log names it.
    pub what: &'static str,
    /// How it was found.
    pub cls: Class,
}

impl Why {
    /// A kernel's reason for stopping (`None`: none the hook knows, a fault).
    #[must_use]
    pub fn stopped(why: Option<&'static str>) -> Self {
        why.map_or(Why { what: "(the kernel stopped, its why found nothing)", cls: Class::Unexplained }, |what| Why {
            what,
            cls: Class::Kernel,
        })
    }

    /// As the log writes it: `<what> <how>`.
    #[must_use]
    pub fn text(self) -> String {
        format!("{} {}", self.what, self.cls.name())
    }
}

/// The reason the current call's answer noted, and whether the answer counted it already.
#[derive(Debug, Clone, Copy)]
pub struct Noted {
    /// The reason.
    pub why: Why,
    /// Whether it is counted already (a kernel's stop is counted when it is noted).
    pub counted: bool,
}

/// A piece's reasons kept at most; the last one takes the rest.
pub const KEYS: usize = 96;

/// A reason's row.
#[derive(Debug, Clone)]
pub struct Key {
    /// The reason.
    pub why: Why,
    /// The calls put down to it.
    pub calls: i64,
    /// The records they left to the lifted code.
    pub records: i64,
    /// The calls of it an area saved for a replay (its own capture's count).
    pub captured: i64,
}

/// A piece's counts and its reasons.
#[derive(Debug, Default)]
pub struct Table {
    /// Calls.
    pub calls: i64,
    /// Calls declined, whole or in part.
    pub declined: i64,
    /// Records.
    pub records: i64,
    /// Records left to the lifted code.
    pub lifted: i64,
    /// The reasons' rows, in the order they were first seen.
    pub keys: Vec<Key>,
}

impl Table {
    /// The row for a reason; the last row takes what does not fit.
    pub fn key(&mut self, w: Why) -> usize {
        if let Some(i) = self.keys.iter().position(|e| e.why == w) {
            return i;
        }
        if self.keys.len() == KEYS {
            return KEYS - 1;
        }
        let why = if self.keys.len() == KEYS - 1 { Why { what: "(other reasons)", cls: Class::Other } } else { w };
        self.keys.push(Key { why, calls: 0, records: 0, captured: 0 });
        self.keys.len() - 1
    }

    /// After an answer: the call's records, those done natively, and whether the call was declined (whole or in
    /// part); a declined call the answer did not count is put down to the reason it noted (`noted`, or to none: a
    /// fault).
    pub fn call(&mut self, records: u64, native: u64, declined: bool, noted: Option<Noted>) {
        self.calls += 1;
        self.records += records as i64;
        self.lifted += (records - native) as i64;
        if declined {
            self.declined += 1;
            if !noted.is_some_and(|n| n.counted) {
                let why = noted.map_or(Why { what: "(no reason noted)", cls: Class::Unexplained }, |n| n.why);
                let i = self.key(why);
                self.keys[i].calls += 1;
                self.keys[i].records += (records - native) as i64;
            }
        }
    }

    /// A kernel stopped at record `done` of `n` for the reason `w`: counted; its row.
    pub fn stop(&mut self, w: Why, n: u64, done: u64) -> usize {
        let i = self.key(w);
        self.keys[i].calls += 1;
        self.keys[i].records += (n - done) as i64;
        i
    }

    /// A reason's count: (calls, records), `None` when it has no row.
    #[must_use]
    pub fn find(&self, what: &str, cls: Class) -> Option<(i64, i64)> {
        self.keys.iter().find(|e| e.why.what == what && e.why.cls == cls).map(|e| (e.calls, e.records))
    }

    /// The piece's lines, `head` first (`<area> declines <piece>`): one or two, its reasons by records.
    pub fn log(&self, head: &str) {
        let mut order: Vec<&Key> = self.keys.iter().collect();
        order.sort_by(|a, b| b.records.cmp(&a.records).then(b.calls.cmp(&a.calls)));
        let all = if self.records > 0 { self.records as f64 } else { 1.0 };
        let mut line = format!(
            "{head}: calls {} (declined {}), records {}, lifted {} ({:.1} %)",
            self.calls,
            self.declined,
            self.records,
            self.lifted,
            100.0 * self.lifted as f64 / all
        );
        let (mut lines, mut shown) = (1, 0);
        for e in &order {
            let item = format!(
                "; {}: calls {}, records {} ({:.1} %)",
                e.why.text(),
                e.calls,
                e.records,
                100.0 * e.records as f64 / all
            );
            if line.len() + item.len() >= 1000 - 40 {
                if lines == 2 {
                    break;
                }
                host_sys::log::info(&line);
                lines += 1;
                line = format!("{head} (more)");
            }
            line += &item;
            shown += 1;
        }
        if shown < order.len() {
            line += &format!("; +{} more reasons", order.len() - shown);
        }
        host_sys::log::info(&line);
    }
}
