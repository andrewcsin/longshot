//! Native model bounds and transform history.
#![allow(unsafe_code)]
mod ffi;
mod layout;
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
    at: u64,
    len: usize,
    expected: [u8; 32],
}
impl Output {
    fn new(at: u64, len: usize) -> Result<Self, Error> {
        pieces::field(at, 0, len as u64)?;
        let (base, end) = host_sys::info::image_span();
        if end > base && mem::overlaps(at, len as u64, base, end - base) {
            return Err(Error::Image);
        }
        Ok(Self { at, len, ..Self::default() })
    }
    fn read(&self) -> [u8; 32] {
        let mut bytes = [0u8; 32];
        if self.len != 0 {
            let ptr = mem::host(self.at, self.len as u64).expect("resolved output");
            // SAFETY: the whole output was resolved at entry. Only its initialized bytes are read.
            unsafe {
                core::ptr::copy_nonoverlapping(ptr, bytes.as_mut_ptr(), self.len);
            }
        }
        bytes
    }
    fn store(&self) {
        let ptr = mem::host(self.at, self.len as u64).expect("resolved output");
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
    callback: SiteFn,
    answer: fn(&mut SiteCx<'_, '_>, i32, bool, &mut [Output]) -> Result<Output, Error>,
}
const MODEL_BOX: Piece = Piece {
    slot: 0,
    site: "bounds.modelBox",
    entry: layout::BOX,
    callback: |cx| run::<8>(&MODEL_BOX, cx),
    answer: pieces::model_box,
};
const BOUNDING_SPHERE: Piece = Piece {
    slot: 1,
    site: "bounds.boundingSphere",
    entry: layout::BOUNDING_SPHERE,
    callback: |cx| run::<2>(&BOUNDING_SPHERE, cx),
    answer: pieces::bounding_sphere,
};
const SPHERE_MERGE: Piece = Piece {
    slot: 2,
    site: "bounds.sphereMerge",
    entry: layout::MERGE,
    callback: |cx| run::<0>(&SPHERE_MERGE, cx),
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
fn run<const FRAME_GROUPS: usize>(piece: &Piece, cx: &mut SiteCx<'_, '_>) -> i32 {
    if INSIDE.get() {
        return 0;
    }
    let Some(checking) = checking() else { return 0 };
    let id = piece.slot;
    // SAFETY: only the calling guest thread accesses its FPCR. The plain path needs no register-file copy.
    let fpcr = unsafe { (*native_hook::regs::ctx(cx)).fpcr };
    let mut frame: [Output; FRAME_GROUPS] = core::array::from_fn(|_| Output::default());
    let result = if !stock(id) {
        Err(Error::Patch)
    } else if fpcr & native_hook::regs::FPCR_NOT_PLAIN != 0 {
        Err(Error::Gate)
    } else if checking && !host_sys::call::has(piece.entry) {
        Err(Error::NoLift)
    } else {
        (piece.answer)(cx, ((fpcr >> 24) & 1) as i32, checking, &mut frame)
    };
    let out = match result {
        Ok(out) => out,
        Err(e) => {
            stats::call(id, Some(e));
            return 0;
        }
    };
    if checking {
        let r = Regs::of(cx);
        // The populated-model caller consumes the output box in memory. Empty models and both sphere
        // routines preserve the first argument; bounding sphere also preserves its owner.
        let args = if id == MODEL_BOX.slot {
            usize::from(pieces::word16(r.x[0], layout::MODEL_MESH_COUNT).expect("answered box count") == 0)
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
            for (i, (&want, have)) in part.expected[..part.len].iter().zip(part.read()).enumerate() {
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

fn checking() -> Option<bool> {
    match mode() {
        Mode::Off => None,
        Mode::On if host_sys::paths::ab_value(c"HOS_NATIVE_BOUNDS", 1) == 0 => None,
        Mode::On => Some(false),
        Mode::Check => Some(true),
    }
}

/// Callbacks selected at startup by HOS_NATIVE_BOUNDS.
#[must_use]
pub fn callbacks() -> Vec<(&'static str, SiteFn)> {
    if mode() == Mode::Off {
        return Vec::new();
    }
    let sites = PIECES.iter().map(|p| (p.site, p.callback)).collect();
    #[cfg(feature = "rotation")]
    let sites = rotation::install(sites, mode());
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
