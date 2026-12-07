//! The particle system's native engine hooks. Each site takes one complete call or falls through untouched.
#![allow(unsafe_code)]
mod ffi;
mod kernels;
mod layout;
mod memory;
mod regions;

use game_sites::{SiteCx, SiteFn, SiteId};
use native_hook::{
    Mode, Regs, Stock, check,
    declines::{Key, Table, Why},
    stats::{Lines, Local, Totals},
};
use std::{
    cell::{Cell, RefCell},
    sync::atomic::{AtomicU8, Ordering::Relaxed},
};

#[derive(Debug, Copy, Clone, PartialEq, Eq)]
enum Site {
    Gravity,
    Velocity,
    Pemit,
    Clocks,
    LiveList,
    Rows1,
    Rows2,
    CreateIndex,
    CreateEntries,
    Count,
    Packet,
    Reschedule,
    Advance,
}
impl Site {
    fn piece(self) -> usize {
        match self {
            Self::Gravity => 0,
            Self::Pemit => 1,
            Self::Clocks | Self::LiveList => 2,
            Self::Rows1 | Self::Rows2 => 3,
            Self::CreateIndex | Self::CreateEntries => 4,
            Self::Velocity => 6,
            _ => 5,
        }
    }
    /// The code a wired site's kernel stands in for (layout's `*_CODE`); none for the unwired sites, which no build
    /// installs (a test holds every site the table declares to one).
    fn code(self) -> Option<&'static Stock> {
        match self {
            Self::Gravity => Some(&GRAVITY_CODE),
            Self::CreateIndex => Some(&INDEX_CODE),
            Self::CreateEntries => Some(&ENTRIES_CODE),
            Self::Velocity => Some(&VELOCITY_CODE),
            _ => None,
        }
    }
    fn diff(self, w: &Regs, g: &Regs) -> Option<String> {
        const fn mask(values: &[u32]) -> u32 {
            let mut i = 0;
            let mut v = 0;
            while i < values.len() {
                v |= 1 << values[i];
                i += 1
            }
            v
        }
        let (x, v) = match self {
            Self::Velocity => (mask(&[24, 25, 26, 27, 31]), 0),
            Self::Pemit => (mask(&[19, 20, 21, 22, 23, 25, 29, 31]), 0),
            Self::CreateIndex => (mask(&[19, 22, 28, 29, 31]), 0),
            Self::CreateEntries => (mask(&[19, 26, 27, 28, 29, 31]), 0),
            Self::Count => (mask(&[8, 19]), mask(&[1, 8, 11])),
            Self::Packet => (mask(&[0, 1, 2]), 0),
            Self::Advance | Self::Reschedule => (mask(&[29, 31]), 0),
            _ => (0, 0),
        };
        if w.fpcr != g.fpcr {
            return Some(format!("FPCR host {:#x} lifted {:#x}", w.fpcr, g.fpcr));
        }
        let extra = check::kept_diff(w, g, x, v);
        if matches!(self, Self::CreateEntries | Self::CreateIndex) {
            extra.or_else(|| {
                (8..16).find(|&n| w.v[n][0] != g.v[n][0]).map(|n| format!("v{n} preserved low half differs"))
            })
        } else if self == Self::Velocity {
            extra.or_else(|| (w.v[15][0] != g.v[15][0]).then(|| "v15 preserved low half differs".to_owned()))
        } else if self == Self::Pemit {
            extra
        } else {
            extra.or_else(|| check::seen_diff(w, g, 0))
        }
    }
}

// Whether no ExeFS patch of the build writes the code a wired piece stands in for, asked on its first call.
static GRAVITY_CODE: Stock = Stock::new(&layout::GRAVITY_CODE);
static INDEX_CODE: Stock = Stock::new(&layout::INDEX_CODE);
static ENTRIES_CODE: Stock = Stock::new(&layout::ENTRIES_CODE);
static VELOCITY_CODE: Stock = Stock::new(&layout::VELOCITY_CODE);
/// Forget what the pieces were told about patches (installation, and tests that publish other ranges).
fn forget_stock() {
    for code in [&GRAVITY_CODE, &INDEX_CODE, &ENTRIES_CODE, &VELOCITY_CODE, &kernels::STOCK_BASIS] {
        code.forget();
    }
}

/// A call whose code a patch of the build writes, or a build that does not say (no `exefs_ranges.txt`): translated.
const PATCHED: &str = "patched or unknown code";
const REASONS: [&str; 25] = [
    "fpcr",
    "isa",
    "range",
    "store",
    "image",
    "alias",
    "constant",
    "value",
    "power",
    "ring",
    "slot",
    "matrix",
    "finishing",
    "shape",
    "fz round-up",
    "limit",
    "check span",
    "mxcsr",
    "check range",
    "check store",
    "generator",
    "page",
    PATCHED,
    "unknown",
    "lift",
];
const ANSWER: usize = REASONS.len();
const COMPARE: usize = ANSWER + 1;
const MISMATCH: usize = COMPARE + 1;
const OPEN: usize = MISMATCH + 1;
// Each thread counts its calls in its own table (LOCAL) and adds it to these every FLUSH_CALLS calls; check mode's
// comparisons, mismatches and open answers go straight in.
static STATS: Totals<7, { OPEN + 1 }> = Totals::new();
static MODE: AtomicU8 = AtomicU8::new(u8::MAX);
const UNLOGGED: u8 = 4;
fn mode(log: bool) -> Mode {
    let mut bits = MODE.load(Relaxed);
    if bits == u8::MAX {
        let read = native_hook::read_mode("HOS_NATIVE_VFX") as u8 | UNLOGGED;
        bits = MODE.compare_exchange(u8::MAX, read, Relaxed, Relaxed).err().unwrap_or(read);
    }
    if log && bits & UNLOGGED != 0 && MODE.compare_exchange(bits, bits & !UNLOGGED, Relaxed, Relaxed).is_ok() {
        host_sys::log::info(if bits & 3 == Mode::Check as u8 {
            "vfx: comparing native particle effects"
        } else {
            "vfx: native particle effects"
        });
    }
    match bits & 3 {
        0 => Mode::Off,
        1 => Mode::On,
        _ => Mode::Check,
    }
}
struct Pending {
    site: Site,
    regs: Regs,
    bytes: Vec<memory::CopyRegion>,
}
impl Pending {
    fn compare(mut self, r: &Regs) {
        let p = self.site.piece();
        STATS.add(p, OPEN, -1);
        STATS.add(p, COMPARE, 1);
        let diff = self.bytes.iter_mut().find_map(memory::CopyRegion::diff).or_else(|| self.site.diff(&self.regs, r));
        if let Some(msg) = diff {
            STATS.add(p, MISMATCH, 1);
            // The run's first mismatch is described; the rest are counted.
            if STATS.first_report() {
                host_sys::log::info(&format!("vfx {:?} mismatch (the first): {msg}", self.site));
            }
        }
    }
}
thread_local! {
    static LOCAL: RefCell<Local<7, { OPEN + 1 }>> = const { RefCell::new(Local::new()) };
    static INSIDE: Cell<bool> = const { Cell::new(false) };
    static PENDING: RefCell<Vec<Pending>> = const { RefCell::new(Vec::new()) };
}
fn decline(site: Site, why: &str) -> i32 {
    let i = REASONS.iter().position(|&s| s == why).unwrap_or(REASONS.len() - 2);
    tally(site.piece(), i);
    0
}
fn tally(piece: usize, what: usize) {
    LOCAL.with_borrow_mut(|l| l.count(piece, what, 1));
}
/// This thread's counts into the totals.
fn flush() {
    LOCAL.with_borrow_mut(|l| l.flush(&STATS));
}
#[inline(always)]
fn enter<const CHECK: bool>(site: Site, cx: &mut SiteCx<'_, '_>) -> i32 {
    let bypass = if CHECK {
        site == Site::Gravity && INSIDE.get()
    } else {
        host_sys::paths::ab_value(c"HOS_NATIVE_VFX", 1) == 0
    };
    if bypass {
        return 0;
    }
    let due = LOCAL.with_borrow_mut(|l| {
        let due = l.call_done();
        if due {
            l.flush(&STATS);
        }
        due
    });
    if due && STATS.log_due() {
        log_totals();
    }
    // Before any guest read, in check mode too: a piece this build's kernels cannot answer, or a patched routine, runs
    // translated.
    if !PIECES[site.piece()].answers_here() {
        return decline(site, "isa");
    }
    if site.code().is_some_and(|code| !code.is_stock()) {
        return decline(site, PATCHED);
    }
    if CHECK {
        return compare(site, cx);
    }
    memory::begin::<false>();
    if let Err(w) = run_native(site, cx) {
        return decline(site, if w == "store" && memory::refused_image() { "image" } else { w });
    }
    tally(site.piece(), ANSWER);
    memory::mark();
    1
}

#[inline(always)]
fn run_native(site: Site, cx: &mut SiteCx<'_, '_>) -> memory::Outcome {
    let guest = cx.guest();
    match site {
        Site::CreateIndex => {
            return kernels::create_index::<false>(
                guest.x(20),
                guest.x(21),
                guest.x(22),
                guest.x(26),
                guest.w(27) as i32,
            );
        }
        Site::CreateEntries => return kernels::create_entries::<false>(guest.x(19), guest.x(20)),
        Site::Clocks | Site::LiveList => {
            // SAFETY: the hook owns the guest registers. Only the FPCR field is read.
            let fpcr = unsafe { (*guest.as_raw()).fpcr };
            kernels::gate_fp(fpcr, false)?;
            let fz = ((fpcr >> 24) & 1) as i32;
            return if site == Site::Clocks {
                kernels::ecalc::<false>(site, guest.x(20), guest.vreg_u64(8) as u32, 0, fz)
            } else {
                kernels::ecalc::<false>(site, guest.x(20), 0, guest.w(23), fz)
            };
        }
        _ => {}
    }
    let mut r = Regs::of(cx);
    kernels::gate(site, &r)?;
    kernels::run::<false>(site, &mut r)?;
    match site {
        Site::Count => {
            let g = cx.guest();
            g.set_x(19, r.x[19]);
            for i in [1, 8, 11] {
                g.set_vreg(i, r.v[i]);
            }
        }
        Site::Packet => {
            let g = cx.guest();
            for i in 0..3 {
                g.set_x(i, r.x[i]);
            }
        }
        _ => {}
    }
    Ok(())
}

#[cold]
fn compare(site: Site, cx: &mut SiteCx<'_, '_>) -> i32 {
    // The gravity comparison runs layout::GRAVITY, where the site table places vfx.gravity in the one build it names.
    // A build the table does not place it in can still resolve the site by its signature: there it stands aside.
    if site == Site::Gravity && !game_sites::placed("vfx.gravity") {
        return decline(site, "lift");
    }
    let mut r = Regs::of(cx);
    PENDING.with_borrow_mut(|p| {
        p.retain(|old| old.regs.x[31] > r.x[31] || (old.regs.x[31] == r.x[31] && old.site != site));
    });
    if let Err(w) = kernels::gate(site, &r) {
        return decline(site, w);
    }
    memory::begin::<true>();
    if let Err(w) = regions::regions(site, &r).and_then(memory::copies) {
        return decline(site, if matches!(w, "range" | "store") { "check range" } else { w });
    }
    let answer = kernels::run::<true>(site, &mut r);
    let copies = memory::take();
    if let Err(w) = answer {
        // A kernel may ask for a destination wider than the routine's writes before it knows their extent (create's
        // tables), and miss the copies or meet the image there, then decline for a reason of its own: only a store
        // it was refused is labelled by where the refusal came from.
        return decline(
            site,
            if w != "store" {
                w
            } else if memory::refused_image() {
                "image"
            } else if memory::missed_copy() {
                "check store"
            } else {
                w
            },
        );
    }
    let p = site.piece();
    STATS.add(p, ANSWER, 1);
    STATS.add(p, OPEN, 1);
    let pending = Pending { site, regs: r, bytes: copies };
    if site == Site::Gravity {
        INSIDE.set(true);
        // SAFETY: this hook owns the running guest context. Its entry falls through while INSIDE is set.
        let ran = unsafe { host_sys::call::run_on(native_hook::regs::ctx(cx), layout::GRAVITY) };
        INSIDE.set(false);
        if ran {
            pending.compare(&Regs::of(cx))
        }
        return i32::from(ran);
    }
    PENDING.with_borrow_mut(|v| v.push(pending));
    0
}
// A return event runs even when the translated activation bypassed every comparison.
fn left(cx: &mut SiteCx<'_, '_>) -> i32 {
    let caller_sp = cx.guest().sp();
    PENDING.with_borrow_mut(|pending| pending.retain(|p| p.regs.x[31] >= caller_sp));
    0
}
fn finish(cx: &mut SiteCx<'_, '_>, sites: &[Site]) -> i32 {
    PENDING.with_borrow_mut(|v| {
        let regs = Regs::of(cx);
        v.retain(|p| p.regs.x[31] >= regs.x[31]);
        for site in sites {
            if let Some(i) = v.iter().position(|p| p.site == *site && p.regs.x[31] == regs.x[31]) {
                v.remove(i).compare(&regs)
            }
        }
    });
    0
}
macro_rules! head {
    ($name:ident,$site:ident) => {
        fn $name<const CHECK: bool>(cx: &mut SiteCx<'_, '_>) -> i32 {
            enter::<CHECK>(Site::$site, cx)
        }
    };
}
macro_rules! tail {
    ($name:ident, $($site:ident),+) => {
        fn $name(cx: &mut SiteCx<'_, '_>) -> i32 {
            finish(cx, &[$(Site::$site),+])
        }
    };
}
head!(gravity, Gravity);
head!(velocity, Velocity);
tail!(velocity_end, Velocity);
head!(pemit, Pemit);
head!(clocks, Clocks);
head!(live, LiveList);
head!(rows1, Rows1);
head!(rows2, Rows2);
head!(index, CreateIndex);
head!(entries, CreateEntries);
head!(count, Count);
head!(packet, Packet);
head!(reschedule, Reschedule);
head!(advance, Advance);
tail!(pemit_end, Pemit);
tail!(clocks_end, Clocks);
tail!(live_end, LiveList);
tail!(rows_end, Rows1, Rows2);
tail!(index_end, CreateIndex);
tail!(entries_end, CreateEntries);
tail!(count_end, Count);
tail!(packet_end, Packet);
tail!(time_end, Reschedule, Advance);

/// The CPU level a piece's kernels need to answer. Every piece is installed on every build; a `V3` piece on a build
/// whose kernels are not built for x86-64-v3 (the target's baseline, as a crate's own tests build them) declines each
/// call at once (`isa`), before any guest read, and the call runs translated.
enum Level {
    Any,
    V3,
}
// Whether the C kernels were built for x86-64-v3: fixed when they are compiled, asked once.
static FAST_BUILD: std::sync::LazyLock<bool> = std::sync::LazyLock::new(|| {
    // SAFETY: reports the CPU features used to compile the game's C kernels.
    unsafe { ffi::vfx_fast_build() != 0 }
});

struct Piece {
    name: &'static str,
    heads: &'static [(&'static str, SiteFn, SiteFn)],
    ends: &'static [(&'static str, SiteFn)],
    level: Level,
    returns: &'static [&'static str],
}
impl Piece {
    /// Whether this build's kernels can answer for the piece.
    fn answers_here(&self) -> bool {
        match self.level {
            Level::Any => true,
            Level::V3 => *FAST_BUILD || plain_in_tests(),
        }
    }
}
/// A crate test may run a V3 piece's plain kernels on a baseline build, to test them (tests::PLAIN); the game never.
#[cfg(test)]
fn plain_in_tests() -> bool {
    tests::PLAIN.get()
}
#[cfg(not(test))]
const fn plain_in_tests() -> bool {
    false
}
macro_rules! binding {
    ($name:literal, $callback:ident) => {
        ($name, $callback::<false>, $callback::<true>)
    };
}
// Keep the unwired callbacks available to the crate tests. Only declared sites are installed.
const PIECES: [Piece; 7] = [
    Piece { name: "gravity", heads: &[binding!("vfx.gravity", gravity)], ends: &[], returns: &[], level: Level::V3 },
    Piece {
        name: "pemit",
        heads: &[binding!("vfx.pemit", pemit)],
        ends: &[("vfx.pemitEnd", pemit_end)],
        returns: &["vfx.pemitReturn"],
        level: Level::V3,
    },
    Piece {
        name: "ecalc",
        heads: &[binding!("vfx.clocks", clocks), binding!("vfx.liveList", live)],
        ends: &[("vfx.clocksEnd", clocks_end), ("vfx.liveListEnd", live_end)],
        returns: &["vfx.updateReturn"],
        level: Level::Any,
    },
    Piece {
        name: "erows",
        heads: &[binding!("vfx.rows1", rows1), binding!("vfx.rows2", rows2)],
        ends: &[("vfx.rowsEnd", rows_end)],
        returns: &["vfx.updateReturn"],
        level: Level::V3,
    },
    Piece {
        name: "create",
        heads: &[binding!("vfx.createIndex", index), binding!("vfx.createEntries", entries)],
        ends: &[("vfx.createIndexEnd", index_end), ("vfx.createEntriesEnd", entries_end)],
        returns: &["vfx.indexReturn", "vfx.entriesReturn"],
        level: Level::Any,
    },
    Piece {
        name: "emission",
        heads: &[
            binding!("vfx.count", count),
            binding!("vfx.packet", packet),
            binding!("vfx.reschedule", reschedule),
            binding!("vfx.advance", advance),
        ],
        ends: &[("vfx.countEnd", count_end), ("vfx.packetEnd", packet_end), ("vfx.timeEnd", time_end)],
        returns: &["vfx.emissionReturn"],
        level: Level::V3,
    },
    Piece {
        name: "velocity",
        heads: &[binding!("vfx.velocity", velocity)],
        ends: &[("vfx.velocityEnd", velocity_end)],
        returns: &["vfx.velocityReturn"],
        level: Level::V3,
    },
];
/// Installed engine callbacks in the configured mode.
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    let selected = mode(false);
    forget_stock();
    let mut result = Vec::new();
    if selected != Mode::Off {
        mode(true);
        for piece in &PIECES {
            result.extend(piece.heads.iter().filter_map(|&(name, native, check)| {
                SiteId::by_name(name).map(|_| (name, if selected == Mode::Check { check } else { native }))
            }));
            if selected == Mode::Check {
                result.extend(piece.ends.iter().copied().filter(|(name, _)| SiteId::by_name(name).is_some()));
                for &name in piece.returns {
                    if SiteId::by_name(name).is_some() && !result.iter().any(|(s, _)| *s == name) {
                        result.push((name, left));
                    }
                }
            }
        }
    }
    result
}
/// Report all workers' results when the game closes.
pub fn end() {
    if mode(false) == Mode::Off {
        return;
    }
    // Other workers' last calls since their latest flush (fewer than FLUSH_CALLS each) are not in the closing line.
    flush();
    log_totals();
}
fn log_totals() {
    for (p, piece) in PIECES.iter().enumerate() {
        let name = piece.name;
        let answered = STATS.get(p, ANSWER);
        let mut t = Table::default();
        for (i, &reason) in REASONS.iter().enumerate() {
            let calls = STATS.get(p, i);
            if calls > 0 {
                t.declined += calls;
                t.keys.push(Key { why: Why::stopped(Some(reason)), calls, records: calls, captured: 0 })
            }
        }
        t.calls = answered + t.declined;
        t.records = t.calls;
        t.lifted = t.declined;
        let mut l = Lines::new(format!("vfx {name}"));
        l.push(&format!(
            " answered {answered}, declined {}, compared {}, MISMATCHES {}, not compared {}",
            t.declined,
            STATS.get(p, COMPARE),
            STATS.get(p, MISMATCH),
            STATS.get(p, OPEN)
        ));
        l.end("");
        t.log(&format!("vfx declines {name}"));
    }
}

#[cfg(test)]
mod tests;
