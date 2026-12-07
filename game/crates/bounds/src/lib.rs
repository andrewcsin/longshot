//! Native model bounds and transform history.
#![allow(unsafe_code)]
mod ffi;
mod input;
mod layout;
mod model;
mod palette;
mod pieces;
#[cfg(feature = "rotation")]
mod rotation;
mod shadow;
mod stats;

use core::cell::Cell;
use core::sync::atomic::{AtomicU8, Ordering::Relaxed};
use game_sites::{SiteCx, SiteFn};
use native_hook::{Mode, Regs, mem};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Error {
    Gate,
    Range,
    Image,
    Alias,
    ClassFunction,
    PerVertex,
    Float,
    /// A word the call leaves is a NaN an operation made (main's lift gives x86's NaN bits there).
    Nan,
    Path,
    Other,
    NoLift,
    Patch,
}
const ERRORS: [Error; 12] = [
    Error::Gate,
    Error::Range,
    Error::Image,
    Error::Alias,
    Error::ClassFunction,
    Error::PerVertex,
    Error::Float,
    Error::Nan,
    Error::Path,
    Error::Other,
    Error::NoLift,
    Error::Patch,
];

#[derive(Default)]
struct Output {
    ptr: *mut u8,
    at: u64,
    len: usize,
    expected: [u8; 32],
    /// Check mode could not snapshot the incoming bytes this group should keep: it is not compared.
    unknown: bool,
}
impl Output {
    fn new(at: u64, len: usize, (base, end): (u64, u64)) -> Result<Self, Error> {
        let ptr = mem::host(at, len as u64).ok_or(Error::Range)?;
        if end > base && mem::overlaps(at, len as u64, base, end - base) {
            return Err(Error::Image);
        }
        Ok(Self { ptr, at, len, ..Self::default() })
    }
    /// Check mode's copy of the group's bytes, `None` where the guest has no memory behind them.
    fn read(&self) -> Option<[u8; 32]> {
        let mut bytes = [0; 32];
        input::snapshot(self.at, &mut bytes[..self.len]).then_some(bytes)
    }
    fn write_bytes(&self) {
        let ptr = self.ptr;
        // SAFETY: the output was checked against the window and image before running the kernel.
        unsafe {
            core::ptr::copy_nonoverlapping(self.expected.as_ptr(), ptr, self.len);
        }
    }
    fn store(&self) {
        self.write_bytes();
        mem::mark(self.at, self.len as u64);
    }
}

struct Piece {
    slot: usize,
    site: &'static str,
    entry: u64,
    code: &'static [(u64, u64)],
    /// The routine's working area below the stack top: every byte of it that no predicted group names keeps its value.
    working: usize,
    plain: SiteFn,
    check: SiteFn,
    ab: SiteFn,
    answer: fn(&mut SiteCx<'_, '_>, i32, bool, &mut [Output]) -> Result<Output, Error>,
}
const MODEL_BOX: Piece = Piece {
    slot: 0,
    site: "bounds.modelBox",
    entry: layout::BOX,
    code: layout::BOX_CODE,
    working: layout::BOX_FRAME,
    plain: |cx| run::<8, false>(&MODEL_BOX, cx),
    check: |cx| run::<8, true>(&MODEL_BOX, cx),
    ab: |cx| if ab_off() { 0 } else { run::<8, false>(&MODEL_BOX, cx) },
    answer: pieces::model_box,
};
const BOUNDING_SPHERE: Piece = Piece {
    slot: 1,
    site: "bounds.boundingSphere",
    entry: layout::BOUNDING_SPHERE,
    code: layout::BOUNDING_SPHERE_CODE,
    working: layout::FRAME as usize,
    plain: |cx| run::<2, false>(&BOUNDING_SPHERE, cx),
    check: |cx| run::<2, true>(&BOUNDING_SPHERE, cx),
    ab: |cx| if ab_off() { 0 } else { run::<2, false>(&BOUNDING_SPHERE, cx) },
    answer: pieces::bounding_sphere,
};
// Independent entry hooks. Removing a piece here leaves the others and their counters intact. Bounding sphere (and
// rotation below) are unwired: slower than main's lift, their sites are not in the site table, so `callbacks` leaves
// them out and the game runs their translated code. Their callbacks stay for the crate's tests.
const PIECES: &[&Piece] = &[&MODEL_BOX, &BOUNDING_SPHERE];
const ROTATION_COUNTER: (usize, &str) = (2, "bounds.rotation");

static STOCK: AtomicU8 = AtomicU8::new(0);

/// Select the hooks whose code is known to be stock after the loader installs the build's patch manifest.
pub fn refresh_patch_ranges() {
    let mut stock = 0;
    for piece in PIECES {
        if host_sys::info::exefs_overlaps(piece.code) == Some(false) {
            stock |= 1 << piece.slot;
        }
    }
    #[cfg(feature = "rotation")]
    if host_sys::info::exefs_overlaps(layout::ROTATION_CODE) == Some(false) {
        stock |= 1 << ROTATION_COUNTER.0;
    }
    STOCK.store(stock, Relaxed);
}
fn stock(slot: usize) -> bool {
    STOCK.load(Relaxed) & (1 << slot) != 0
}

static MODE: AtomicU8 = AtomicU8::new(0);
fn mode() -> Mode {
    match MODE.load(Relaxed) {
        1 => Mode::Off,
        2 => Mode::On,
        3 => Mode::Check,
        _ => {
            let m = native_hook::read_mode("HOS_NATIVE_BOUNDS");
            MODE.store(
                match m {
                    Mode::Off => 1,
                    Mode::On => 2,
                    Mode::Check => 3,
                },
                Relaxed,
            );
            m
        }
    }
}

thread_local! {
    static INSIDE: Cell<bool> = const { Cell::new(false) };
}
fn run<const FRAME_GROUPS: usize, const CHECK: bool>(piece: &Piece, cx: &mut SiteCx<'_, '_>) -> i32 {
    if CHECK && INSIDE.get() {
        return 0;
    }
    let id = piece.slot;
    // SAFETY: only the calling guest thread accesses its FPCR. The plain path needs no register-file copy.
    let fpcr = unsafe { (*native_hook::regs::ctx(cx)).fpcr };
    let mut frame: [Output; FRAME_GROUPS] = core::array::from_fn(|_| Output::default());
    let result = if !stock(id) {
        Err(Error::Patch)
    } else if fpcr & native_hook::regs::FPCR_NOT_PLAIN != 0 {
        Err(Error::Gate)
    } else if CHECK && !host_sys::call::has(piece.entry) {
        Err(Error::NoLift)
    } else {
        (piece.answer)(cx, ((fpcr >> 24) & 1) as i32, CHECK, &mut frame)
    };
    let out = match result {
        Ok(out) => out,
        Err(e) => {
            stats::call(id, Some(e));
            return 0;
        }
    };
    if CHECK {
        let r = Regs::of(cx);
        // The populated-model caller consumes its box in memory. Only the empty model preserves its first argument.
        let args = if id == MODEL_BOX.slot { usize::from(frame[3].len == 0) } else { 2 };
        let working = Working::before(r.x[31], piece.working, &frame);
        INSIDE.set(true);
        // SAFETY: the guest context belongs to the calling thread. The re-entered hook declines via INSIDE.
        let ran = unsafe { host_sys::call::run_on(native_hook::regs::ctx(cx), piece.entry) };
        INSIDE.set(false);
        if !ran {
            stats::call(id, Some(Error::NoLift));
            return 0;
        }
        let got = Regs::of(cx);
        let mut differs = false;
        let mut mismatch = |message: String| {
            host_sys::log::info(&format!("{} MISMATCH {message}", piece.site));
            differs = true;
        };
        compare_memory(&out, &frame, working.as_ref(), &mut mismatch);
        for difference in native_hook::check::seen_differences(&r, &got, 0) {
            mismatch(difference);
        }
        for i in 0..args {
            if r.x[i] != got.x[i] {
                mismatch(format!("x{i} native {:x} lifted {:x}", r.x[i], got.x[i]));
            }
        }
        stats::compare(id, differs);
    } else {
        // Both frames are smaller than a page. Every page in the hull contains
        // an actual store, including when the saved groups straddle a page.
        let mut first = u64::MAX;
        let mut end = 0;
        for part in frame.iter().filter(|p| p.len != 0) {
            part.write_bytes();
            first = first.min(part.at);
            end = end.max(part.at + part.len as u64);
        }
        if first < end {
            mem::mark(first, end - first);
        }
    }
    stats::call(id, None);
    1
}

/// Check mode's picture of a whole function's working area: its bytes at the call, with every group the kernel
/// predicts laid over them. The routine leaves every other byte of the area as it was.
struct Working {
    bottom: u64,
    len: usize,
    expected: [u8; layout::BOX_FRAME],
}
impl Working {
    /// `None` when the area cannot be copied whole, or a predicted group falls outside it.
    fn before(sp: u64, len: usize, frame: &[Output]) -> Option<Self> {
        let bottom = sp.checked_sub(len as u64)?;
        let mut expected = [0; layout::BOX_FRAME];
        let area = expected.get_mut(..len)?;
        if !input::snapshot(bottom, area) {
            return None;
        }
        // A group whose incoming bytes check mode could not copy keeps them: the area's copy already holds them.
        for part in frame.iter().filter(|p| p.len != 0 && !p.unknown) {
            let i = usize::try_from(part.at.checked_sub(bottom)?).ok()?;
            area.get_mut(i..i.checked_add(part.len)?)?.copy_from_slice(&part.expected[..part.len]);
        }
        Some(Self { bottom, len, expected })
    }
    /// Every byte of the area after the lifted run against the prediction: `false` when it cannot be copied.
    fn compare(&self, mismatch: &mut impl FnMut(String)) -> bool {
        let mut now = [0; layout::BOX_FRAME];
        if !input::snapshot(self.bottom, &mut now[..self.len]) {
            return false;
        }
        for (i, (&want, &have)) in self.expected[..self.len].iter().zip(&now[..self.len]).enumerate() {
            if want != have {
                let (at, below) = (self.bottom + i as u64, self.len - i);
                mismatch(format!("frame byte at {at:#x} (stack top - {below:#x}) native {want:02x} lifted {have:02x}"));
            }
        }
        true
    }
}

fn compare_memory(out: &Output, frame: &[Output], working: Option<&Working>, mismatch: &mut impl FnMut(String)) {
    // The whole working area when check mode could copy it before and after the lifted run, else the predicted groups.
    let whole = working.is_some_and(|w| w.compare(&mut *mismatch));
    let mut compare = |name: &str, part: &Output, snapshot: Option<&[u8]>| {
        let local;
        let bytes = if let Some(bytes) = snapshot {
            bytes
        } else if let Some(bytes) = part.read() {
            local = bytes;
            &local[..part.len]
        } else {
            // Not compared: the guest has no memory behind these bytes now.
            return;
        };
        for (i, (&want, &have)) in part.expected[..part.len].iter().zip(bytes).enumerate() {
            if want != have {
                mismatch(format!("{name} byte {i} at {:#x} native {want:02x} lifted {have:02x}", part.at));
            }
        }
    };
    if out.len != 0 {
        compare("output", out, None);
    }
    if whole {
        return;
    }
    let active = frame.iter().filter(|p| p.len != 0 && !p.unknown);
    let Some(first) = active.clone().map(|p| p.at).min() else { return };
    let end = active.clone().map(|p| p.at + p.len as u64).max().unwrap();
    let mut bytes = [0; layout::BOX_FRAME];
    let available = input::snapshot(first, &mut bytes[..(end - first) as usize]);
    for part in active {
        let i = (part.at - first) as usize;
        compare("frame", part, available.then(|| &bytes[i..i + part.len]));
    }
}

fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_BOUNDS", 1) == 0
}

/// Whether this build's site table has the site: an unwired piece's sites are not in it.
fn placed(site: &str) -> bool {
    game_sites::SiteId::by_name(site).is_some()
}

/// Callbacks selected at startup by HOS_NATIVE_BOUNDS: the wired pieces' only (model box).
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    every_callback().into_iter().filter(|&(site, _)| placed(site)).collect()
}

/// Every piece's callbacks in the selected mode, the unwired pieces' too.
fn every_callback() -> Vec<(&'static str, SiteFn)> {
    let mode = mode();
    if mode == Mode::Off {
        return Vec::new();
    }
    let ab = mode == Mode::On && host_sys::paths::switch("HOS_AB").is_some_and(|v| v.starts_with("HOS_NATIVE_BOUNDS="));
    let sites = PIECES
        .iter()
        .map(|p| {
            (
                p.site,
                if mode == Mode::Check {
                    p.check
                } else if ab {
                    p.ab
                } else {
                    p.plain
                },
            )
        })
        .collect();
    #[cfg(feature = "rotation")]
    let sites = rotation::install(sites, mode, ab);
    sites
}

/// Log the final counts for every piece.
pub fn end() {
    if mode() != Mode::Off {
        stats::log(true);
    }
}

#[cfg(test)]
mod tests;
