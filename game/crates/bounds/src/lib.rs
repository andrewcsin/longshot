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
    Path,
    Other,
    NoLift,
    Patch,
}
const ERRORS: [Error; 11] = [
    Error::Gate,
    Error::Range,
    Error::Image,
    Error::Alias,
    Error::ClassFunction,
    Error::PerVertex,
    Error::Float,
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
}
impl Output {
    fn new(at: u64, len: usize) -> Result<Self, Error> {
        let ptr = mem::host(at, len as u64).ok_or(Error::Range)?;
        let (base, end) = host_sys::info::image_span();
        if end > base && mem::overlaps(at, len as u64, base, end - base) {
            return Err(Error::Image);
        }
        Ok(Self { ptr, at, len, ..Self::default() })
    }
    fn read(&self) -> Result<[u8; 32], Error> {
        let mut bytes = [0; 32];
        input::copy(self.at, &mut bytes[..self.len])?;
        Ok(bytes)
    }
    fn store(&self) {
        let ptr = self.ptr;
        // SAFETY: the output was checked against the window and image before running the kernel.
        unsafe {
            core::ptr::copy_nonoverlapping(self.expected.as_ptr(), ptr, self.len);
        }
        mem::mark(self.at, self.len as u64);
    }
}

struct Piece {
    slot: usize,
    site: &'static str,
    entry: u64,
    plain: SiteFn,
    check: SiteFn,
    ab: SiteFn,
    answer: fn(&mut SiteCx<'_, '_>, i32, bool, &mut [Output]) -> Result<Output, Error>,
}
const MODEL_BOX: Piece = Piece {
    slot: 0,
    site: "bounds.modelBox",
    entry: layout::BOX,
    plain: |cx| run::<8, false>(&MODEL_BOX, cx),
    check: |cx| run::<8, true>(&MODEL_BOX, cx),
    ab: |cx| if ab_off() { 0 } else { run::<8, false>(&MODEL_BOX, cx) },
    answer: pieces::model_box,
};
const BOUNDING_SPHERE: Piece = Piece {
    slot: 1,
    site: "bounds.boundingSphere",
    entry: layout::BOUNDING_SPHERE,
    plain: |cx| run::<2, false>(&BOUNDING_SPHERE, cx),
    check: |cx| run::<2, true>(&BOUNDING_SPHERE, cx),
    ab: |cx| if ab_off() { 0 } else { run::<2, false>(&BOUNDING_SPHERE, cx) },
    answer: pieces::bounding_sphere,
};
const SPHERE_MERGE: Piece = Piece {
    slot: 2,
    site: "bounds.sphereMerge",
    entry: layout::MERGE,
    plain: |cx| run::<0, false>(&SPHERE_MERGE, cx),
    check: |cx| run::<0, true>(&SPHERE_MERGE, cx),
    ab: |cx| if ab_off() { 0 } else { run::<0, false>(&SPHERE_MERGE, cx) },
    answer: pieces::merge,
};
// Independent entry hooks. Removing a piece here leaves the others and their counters intact.
const PIECES: &[&Piece] = &[&MODEL_BOX, &BOUNDING_SPHERE, &SPHERE_MERGE];
const ROTATION_COUNTER: (usize, &str) = (3, "bounds.rotation");

static STOCK: AtomicU8 = AtomicU8::new(0);

/// Select the hooks whose code is known to be stock after the loader installs the build's patch manifest.
pub fn refresh_patch_ranges() {
    let mut stock = 0;
    for (slot, spans) in [
        (MODEL_BOX.slot, layout::BOX_CODE),
        (BOUNDING_SPHERE.slot, layout::BOUNDING_SPHERE_CODE),
        (SPHERE_MERGE.slot, layout::MERGE_CODE),
        #[cfg(feature = "rotation")]
        (ROTATION_COUNTER.0, layout::ROTATION_CODE),
    ] {
        if host_sys::info::exefs_overlaps(spans) == Some(false) {
            stock |= 1 << slot;
        }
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
        // The populated-model caller consumes the output box in memory. Empty models and both sphere
        // routines preserve the first argument; bounding sphere also preserves its owner.
        let args = if id == MODEL_BOX.slot {
            usize::from(frame[3].len == 0)
        } else if id == BOUNDING_SPHERE.slot {
            2
        } else {
            1
        };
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
        for (name, part) in core::iter::once(("output", &out)).chain(frame.iter().map(|p| ("frame", p))) {
            if part.len == 0 {
                continue;
            }
            let Ok(bytes) = part.read() else {
                mismatch(format!("{name} unreadable at {:#x}", part.at));
                continue;
            };
            for (i, (&want, have)) in part.expected[..part.len].iter().zip(bytes).enumerate() {
                if want != have {
                    mismatch(format!("{name} byte {i} at {:#x} native {want:02x} lifted {have:02x}", part.at));
                }
            }
        }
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
        for part in frame.iter().filter(|p| p.len != 0) {
            part.store();
        }
    }
    stats::call(id, None);
    1
}

fn ab_off() -> bool {
    host_sys::paths::ab_value(c"HOS_NATIVE_BOUNDS", 1) == 0
}

/// Callbacks selected at startup by HOS_NATIVE_BOUNDS.
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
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
