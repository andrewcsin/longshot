//! The counts and the log: per piece, the calls, those answered natively, those left to the lifted code and why, and
//! in check mode the calls compared, not compared and the mismatches.
//!
//! A call's counts are gathered as it runs and published together when it ends, into a table its thread alone writes,
//! under that table's sequence number (odd while it is written): a reader that sees the same even number before and
//! after its copy has a coherent table, every call in it whole (calls = native + lifted; native = compared + not
//! compared + waiting). A thread's table is registered at its first call; when the thread ends its counts are added to
//! the shared retired totals and the table is freed, so short-lived workers leave nothing behind. A snapshot (under the
//! registry's lock, which retirements take too) is the retired totals plus every live table, each coherent; the lines
//! are written from one snapshot. The totals go to the log at most every 10 s (asked every 256 calls of a thread), as
//! an `animation (HOS_NATIVE_ANIMATION=...) <piece>: calls ...; ...` line, and again at the close, with an
//! `animation declines <piece>: ...` line a piece that puts every call left to the lifted code down to its reason
//! (`native_hook::stats` and `native_hook::declines`: the log's clock, the first-mismatch flag, the lines' packing and
//! form; cloth keeps its own flush-every-256 tables, unchanged).

use core::cell::{Cell, RefCell};
use core::sync::atomic::{AtomicI64, AtomicU64, Ordering, fence};
use std::sync::Mutex;

use native_hook::declines::{Class, Key, Table, Why};
use native_hook::stats::{FLUSH_CALLS, Lines, Totals};

use crate::ffi;

/// A piece, as the counts and the log name it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Piece {
    Blend,
    BlendQuat,
    RotRows,
    Curves,
    Palette,
    World,
    Bones,
    Pass,
}

pub(crate) const PIECES: usize = 8;

impl Piece {
    pub const ALL: [Piece; PIECES] = [
        Piece::Blend,
        Piece::BlendQuat,
        Piece::RotRows,
        Piece::Curves,
        Piece::Palette,
        Piece::World,
        Piece::Bones,
        Piece::Pass,
    ];

    /// As the log names it: the piece and its game routine.
    pub fn name(self) -> &'static str {
        [
            "blend f_814f6c60",
            "blend quat f_814f7080",
            "rotation rows f_814f5430",
            "curves f_814f0620",
            "palette f_81500200",
            "world f_81501180",
            "bones f_814f9460",
            "model pass f_802c7420",
        ][self as usize]
    }

    /// The kernel's reasons, by code (a kernel that gives none: one).
    fn kernel_why(self) -> &'static [&'static str] {
        match self {
            Piece::World => &ffi::WORLD_WHY,
            Piece::Bones => &ffi::BONES_WHY,
            Piece::Pass => &ffi::PASS_WHY,
            _ => &[ffi::DECLINED],
        }
    }
}

/// What is counted of a piece: the calls and their outcomes, then a count a reason (see [`Reason`]).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum S {
    /// Calls.
    Calls,
    /// Calls answered natively.
    Native,
    /// Calls left to the lifted code (each put down to a reason).
    Lifted,
    /// Check mode: calls compared.
    Checked,
    /// Check mode: calls answered but not compared (the lifted routine could not be run from the hook, a
    /// destination could not be copied, the loops' way out has no site, or an answer was left at its way out
    /// unreached).
    Unchecked,
    /// Check mode: calls whose results differed.
    Mismatch,
    /// Check mode: the palette loops' answers waiting for their way out (counted as not compared at the close).
    Pending,
}

/// Why a call was left to the lifted code: the hook's own reasons, then the kernel's by code.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Reason {
    /// The float-mode gate: FPCR other than its default but FZ.
    Gate,
    /// `HOS_AB`'s side 1, which runs the switch off.
    Ab,
    /// A range the call writes in the game's image or outside the guest window.
    Output,
    /// A range the hook reads for the kernel (the routine's inputs, a table's cell) not in the window.
    Range,
    /// The blends: the record written over something the routine reads after writing it (the result, the blender, the
    /// sine table or its cell).
    Overlap,
    /// The blends: the blender's multiplicative scale mode (it calls the library's power function: lifted).
    Multiply,
    /// The piece's code is not the game's own: an ExeFS patch of the build writes a byte of it, or the build says
    /// nothing of its patches (`native_hook::Stock`).
    Patched,
    /// The model pass: the same model's last pass was declined, and this is not the call that tries it again.
    Again,
    /// The kernel's reason, by its code.
    Kernel(i32),
}

const NAMED: usize = 7;
/// The hook's own reasons.
const HOOK_REASONS: usize = 8;
/// The most codes a kernel has ([`ffi::PASS_WHY`]).
const KERNEL_CODES: usize = 10;
/// The hook's reasons, then one a kernel code, then the codes outside the kernel's list.
const REASONS: usize = HOOK_REASONS + KERNEL_CODES + 1;
const COUNTS: usize = NAMED + REASONS;

impl Reason {
    fn slot(self) -> usize {
        NAMED
            + match self {
                Reason::Gate => 0,
                Reason::Ab => 1,
                Reason::Output => 2,
                Reason::Range => 3,
                Reason::Overlap => 4,
                Reason::Multiply => 5,
                Reason::Patched => 6,
                Reason::Again => 7,
                Reason::Kernel(k) => {
                    HOOK_REASONS + usize::try_from(k).ok().filter(|&k| k < KERNEL_CODES).unwrap_or(KERNEL_CODES)
                }
            }
    }

    fn why(k: Piece, slot: usize) -> Why {
        let (what, cls) = match slot - NAMED {
            0 => ("gate: FPCR", Class::Call),
            1 => ("HOS_AB: the switch's side off", Class::Call),
            2 => ("memory: an output in the game's image or outside the window", Class::Call),
            3 => ("memory: an input outside the window", Class::Call),
            4 => ("memory: the blend's record or result over another of its inputs", Class::Call),
            5 => ("path: the blender's multiplicative scale mode", Class::Call),
            6 => ("code: patched or unknown code", Class::Call),
            7 => ("again: the model's last pass declined, tried again every 8th call", Class::Call),
            c => {
                let names = k.kernel_why();
                (names.get(c - HOOK_REASONS).copied().unwrap_or(ffi::NO_REASON), Class::Kernel)
            }
        };
        Why { what, cls }
    }
}

/// The log's clock, the first-mismatch flag and the mismatches (added at once, from any thread).
/// The log's clock and the first-mismatch flag.
static TOTALS: Totals<PIECES, COUNTS> = Totals::new();

/// Every count of every piece.
type Counts = [[i64; COUNTS]; PIECES];

/// A thread's published counts: written by that thread alone, under `seq`, read by any.
struct Cells {
    seq: AtomicU64,
    c: [[AtomicI64; COUNTS]; PIECES],
}

impl Cells {
    /// A coherent copy (the writer's sequence number even and unchanged across it).
    fn read(&self, into: &mut Counts) {
        loop {
            let s1 = self.seq.load(Ordering::Acquire);
            if s1 & 1 == 0 {
                let mut t = [[0i64; COUNTS]; PIECES];
                for (row, cells) in t.iter_mut().zip(&self.c) {
                    for (v, c) in row.iter_mut().zip(cells) {
                        *v = c.load(Ordering::Relaxed);
                    }
                }
                fence(Ordering::Acquire);
                if self.seq.load(Ordering::Relaxed) == s1 {
                    for (row, t) in into.iter_mut().zip(&t) {
                        for (v, t) in row.iter_mut().zip(t) {
                            *v += t;
                        }
                    }
                    return;
                }
            }
            core::hint::spin_loop();
        }
    }
}

/// A live table's address in the registry.
struct Live(*const Cells);
// SAFETY: the table is read through atomics only, and freed only by its owner after it left the registry (under the
// registry's lock).
unsafe impl Send for Live {}

/// The live threads' tables, and the counts of the threads that ended.
struct Registry {
    live: Vec<Live>,
    retired: Counts,
}

static REGISTRY: Mutex<Registry> = Mutex::new(Registry { live: Vec::new(), retired: [[0; COUNTS]; PIECES] });

fn registry() -> std::sync::MutexGuard<'static, Registry> {
    REGISTRY.lock().unwrap_or_else(std::sync::PoisonError::into_inner)
}

/// A thread's table, registered while the thread lives; at its end its counts go to the retired totals and it is
/// freed.
struct Mine(Box<Cells>, #[cfg(test)] u64);

/// (the tests': a table made before the last reset brings nothing into the retired totals when its thread ends late)
#[cfg(test)]
static EPOCH: AtomicU64 = AtomicU64::new(0);

impl Mine {
    fn new() -> Self {
        let t =
            Box::new(Cells { seq: AtomicU64::new(0), c: [const { [const { AtomicI64::new(0) }; COUNTS] }; PIECES] });
        registry().live.push(Live(&raw const *t));
        Self(
            t,
            #[cfg(test)]
            EPOCH.load(Ordering::Relaxed),
        )
    }
}

impl Drop for Mine {
    fn drop(&mut self) {
        let mut r = registry();
        let me: *const Cells = &raw const *self.0;
        r.live.retain(|l| l.0 != me);
        #[cfg(test)]
        if self.1 != EPOCH.load(Ordering::Relaxed) {
            return;
        }
        for (row, cells) in r.retired.iter_mut().zip(&self.0.c) {
            for (v, c) in row.iter_mut().zip(cells) {
                *v += c.load(Ordering::Relaxed);
            }
        }
    }
}

thread_local! {
    static MINE: Mine = Mine::new();
    /// The running call's counts, published at its end ([`call_done`], [`commit`]).
    static PENDING_COUNTS: RefCell<Counts> = const { RefCell::new([[0; COUNTS]; PIECES]) };
    static CALLS: Cell<u32> = const { Cell::new(0) };
}

fn add(k: Piece, slot: usize, v: i64) {
    PENDING_COUNTS.with_borrow_mut(|t| t[k as usize][slot] += v);
}

/// `v` more (or fewer) of `s` for piece `k`, in the running call's counts.
pub(crate) fn count(k: Piece, s: S, v: i64) {
    add(k, s as usize, v);
}

/// A call of piece `k` left to the lifted code, for reason `r`.
pub(crate) fn lifted(k: Piece, r: Reason) {
    add(k, S::Lifted as usize, 1);
    add(k, r.slot(), 1);
}

/// The running call's counts published to this thread's table, all at once.
pub(crate) fn commit() {
    let pending = PENDING_COUNTS.with_borrow_mut(core::mem::take);
    publish(|cells| {
        for (row, cells) in pending.iter().zip(cells) {
            for (&v, c) in row.iter().zip(cells) {
                if v != 0 {
                    // (this thread alone writes the cell: a plain load and store, no locked add)
                    c.store(c.load(Ordering::Relaxed) + v, Ordering::Relaxed);
                }
            }
        }
    });
}

/// Publish one complete update under the thread's sequence number.
fn publish(update: impl FnOnce(&[[AtomicI64; COUNTS]; PIECES])) {
    // (a call during the thread's teardown, after its table went: its counts are lost, nothing else)
    let _ = MINE.try_with(|m| {
        let t = &m.0;
        let s = t.seq.load(Ordering::Relaxed);
        t.seq.store(s + 1, Ordering::Relaxed);
        fence(Ordering::Release);
        update(&t.c);
        t.seq.store(s + 2, Ordering::Release);
    });
}

/// A plain call changes only the calls, its outcome and (on a decline) one reason.
pub(crate) fn plain_done(k: Piece, result: Result<(), Reason>) -> i32 {
    publish(|cells| {
        let row = &cells[k as usize];
        let inc = |slot: usize| {
            let cell = &row[slot];
            cell.store(cell.load(Ordering::Relaxed) + 1, Ordering::Relaxed);
        };
        inc(S::Calls as usize);
        match result {
            Ok(()) => inc(S::Native as usize),
            Err(reason) => {
                inc(S::Lifted as usize);
                inc(reason.slot());
            }
        }
    });
    tick();
    i32::from(result.is_ok())
}

/// A call ended: its counts published, and every 256 calls of the thread, the log's line when 10 s have passed.
pub(crate) fn call_done() {
    commit();
    tick();
}

fn tick() {
    let n = CALLS.get() + 1;
    CALLS.set(if n >= FLUSH_CALLS { 0 } else { n });
    if n >= FLUSH_CALLS && TOTALS.log_due() {
        log_line(&snapshot());
    }
}

/// Every count as it stands: the retired totals and each live table, each table coherent.
fn snapshot() -> Counts {
    let r = registry();
    let mut t = r.retired;
    for l in &r.live {
        // SAFETY: a live table, not freed while it is in the registry (its owner removes it under this lock first).
        unsafe { &*l.0 }.read(&mut t);
    }
    t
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

/// Piece `k`'s switch: the model pass's own (`HOS_NATIVE_ANIMATION_PASS`), the leaf pieces' `HOS_NATIVE_ANIMATION`.
fn mode_of(k: Piece) -> crate::Mode {
    if k == Piece::Pass { crate::pass_mode() } else { crate::mode() }
}

/// The log's lines, from `t`: one for the leaf pieces under `HOS_NATIVE_ANIMATION` and one for the model pass under
/// `HOS_NATIVE_ANIMATION_PASS`, each only while its switch is on (each line holds whole pieces and stays under the
/// logger's 1023 characters, split if it must).
fn log_line(t: &Counts) {
    for pass in [false, true] {
        let k0 = if pass { Piece::Pass } else { Piece::Blend };
        let mode = mode_of(k0);
        if mode == crate::Mode::Off {
            continue;
        }
        let check = mode == crate::Mode::Check;
        let (head, switch) =
            if pass { ("animation pass", "HOS_NATIVE_ANIMATION_PASS") } else { ("animation", "HOS_NATIVE_ANIMATION") };
        let mut lines = Lines::new(format!("{head} ({switch}={})", if check { "check" } else { "1" }));
        let mut mism = 0;
        for k in Piece::ALL.into_iter().filter(|&k| (k == Piece::Pass) == pass) {
            let s = |x: S| t[k as usize][x as usize];
            mism += s(S::Mismatch);
            let mut part =
                format!(" {}: calls {}, native {}, lifted {}", k.name(), s(S::Calls), s(S::Native), s(S::Lifted));
            if check {
                part += &format!(
                    ", compared {}, not compared {}, MISMATCHES {}",
                    s(S::Checked),
                    s(S::Unchecked) + s(S::Pending),
                    s(S::Mismatch)
                );
            }
            lines.push(&part);
        }
        lines.end(&if check { format!("; MISMATCHES in all {mism}") } else { String::new() });
    }
}

/// Piece `k`'s calls and its reasons, from `t` (a call is one record).
fn table(t: &Counts, k: Piece) -> Table {
    let row = &t[k as usize];
    let (calls, lifted) = (row[S::Calls as usize], row[S::Lifted as usize]);
    let keys = (NAMED..COUNTS)
        .filter(|&slot| row[slot] > 0)
        .map(|slot| Key { why: Reason::why(k, slot), calls: row[slot], records: row[slot], captured: 0 })
        .collect();
    Table { calls, declined: lifted, records: calls, lifted, keys }
}

/// At the close: the count line and a declines line a piece, all from one snapshot (a loop answer still waiting for
/// its way out is said as not compared).
pub(crate) fn end() {
    commit();
    let t = snapshot();
    log_line(&t);
    for k in Piece::ALL.into_iter().filter(|&k| mode_of(k) != crate::Mode::Off) {
        table(&t, k).log(&format!("animation declines {}", k.name()));
    }
}

/// Check mode: a call of piece `k` whose results differed: counted with the call, and the first of the run said in the
/// log (`what`: where).
pub(crate) fn mismatch(k: Piece, what: &str) {
    add(k, S::Mismatch as usize, 1);
    if TOTALS.first_report() {
        host_sys::log::info(&format!("animation: MISMATCH (the first) in {}: {what}", k.name()));
    }
}

/// Every count, the clock and the first-mismatch report back at zero (a test's: no other thread counting).
#[cfg(test)]
pub(crate) fn reset() {
    let mut r = registry();
    EPOCH.fetch_add(1, Ordering::Relaxed);
    r.retired = [[0; COUNTS]; PIECES];
    for l in &r.live {
        // SAFETY: as in snapshot; no thread counts meanwhile (the tests hold their lock).
        for row in &unsafe { &*l.0 }.c {
            for c in row {
                c.store(0, Ordering::Relaxed);
            }
        }
    }
    drop(r);
    PENDING_COUNTS.with_borrow_mut(|t| *t = [[0; COUNTS]; PIECES]);
    CALLS.set(0);
    TOTALS.reset();
}
