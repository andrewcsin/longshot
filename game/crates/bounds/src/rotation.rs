//! Relative rotation of two transform-history samples.
use super::{Error, ROTATION_COUNTER as COUNTER, checking, layout::rotation::*, pieces::field, stats};
use core::cell::Cell;
use game_sites::{SiteCx, SiteFn};
use native_hook::{Mode, Regs, mem, regs};

const ACOS: u32 = 1;
const ZERO: u32 = 2;
const PREVIOUS: [usize; 9] = [0, 1, 2, 3, 4, 5, 6, 7, 16];
const LATEST: [usize; 9] = [19, 20, 21, 22, 23, 15, 13, 14, 12];

#[repr(C)]
struct Args {
    previous: [u32; 9],
    latest: [u32; 9],
    epsilon: u64,
    fz: i32,
}
#[derive(Default)]
#[repr(C)]
struct ResultBits {
    w: u64,
    xyz: [u64; 3],
    axis: [u64; 3],
    axis_len: u64,
    axis_inv: u64,
    q_scaled: u32,
    axis_scaled: u32,
    negative: u32,
    ends: u32,
}
unsafe extern "C" {
    fn bounds_rot_80021ca0(args: &Args, result: &mut ResultBits) -> i32;
}
#[cfg(test)]
type Kernel = unsafe extern "C" fn(&Args, &mut ResultBits) -> i32;
#[cfg(test)]
thread_local! {
    static KERNEL: Cell<Kernel> = const { Cell::new(bounds_rot_80021ca0) };
}

struct Answer {
    exit: u32,
    scalar: u64,
    axis: [u64; 3],
    frame_word: u32,
    stores: [(u64, u32); 3],
}
impl Answer {
    fn compute(cx: &mut SiteCx) -> Result<Self, Error> {
        let c = regs::ctx(cx);
        // SAFETY: these guest register fields belong to the executing thread throughout the site.
        let (fpcr, sp, object, error, lanes) = unsafe { ((*c).fpcr, (*c).x[31], (*c).x[24], (*c).x[9], &(*c).vreg) };
        if fpcr & regs::FPCR_NOT_PLAIN != 0 {
            return Err(Error::Gate);
        }
        if error & 1 != 0 || field(object, ROT_OBJECT_WORD, 4)?.ld32(0) & 0x7fff_ffff > f32::INFINITY.to_bits() {
            return Err(Error::Path);
        }
        let frame_word = field(sp, ROT_FRAME_WORD, 4)?.ld32(0);
        let mut stores = [(0, 0); 3];
        let (base, end) = host_sys::info::image_span();
        for (store, (offset, source)) in stores.iter_mut().zip(ROT_SPILLS) {
            field(sp, offset, 4)?;
            let at = sp + offset as u64;
            if end > base && mem::overlaps(at, 4, base, end - base) || mem::overlaps(at, 4, ROT_EPSILON, 8) {
                return Err(Error::Image);
            }
            *store = (at, lanes[source][0] as u32);
        }
        let word = |i: usize| lanes[i][0] as u32;
        let args = Args {
            previous: PREVIOUS.map(word),
            latest: LATEST.map(word),
            epsilon: field(ROT_EPSILON, 0, 8)?.ld64(0),
            fz: ((fpcr >> 24) & 1) as i32,
        };
        let mut result = ResultBits::default();
        #[cfg(test)]
        let kernel = KERNEL.get();
        #[cfg(not(test))]
        let kernel = bounds_rot_80021ca0;
        // SAFETY: both C-layout structures are local and the kernel writes only result.
        if unsafe { kernel(&args, &mut result) } == 0 {
            return Err(Error::Float);
        }
        let scalar = match result.ends {
            ACOS => result.w ^ (u64::from(result.negative != 0) << 63),
            ZERO => 0,
            _ => return Err(Error::Other),
        };
        Ok(Self { exit: result.ends, scalar, axis: result.axis, frame_word, stores })
    }
    fn store(&self, cx: &mut SiteCx) {
        let c = regs::ctx(cx);
        for &(at, word) in &self.stores {
            let ptr = mem::host(at, 4).expect("resolved rotation spill");
            // SAFETY: compute checked each four-byte destination before the first store.
            unsafe { ptr.cast::<u32>().write_unaligned(word) };
            mem::mark(at, 4);
        }
        // SAFETY: only the executing thread accesses these fields. Update just the lanes the continuation reads.
        unsafe {
            for (i, &value) in self.axis.iter().enumerate() {
                (*c).vreg[8 + i][0] = value;
            }
            low_word(&mut (*c).vreg[15][0], self.frame_word);
            (*c).vreg[if self.exit == ACOS { 0 } else { 4 }][0] = self.scalar;
            if self.exit == ZERO {
                for (i, word) in THRESHOLDS {
                    low_word(&mut (*c).x[i], word);
                }
            }
        }
    }
}
fn low_word(lane: &mut u64, word: u32) {
    *lane = (*lane & !u64::from(u32::MAX)) | u64::from(word);
}

struct Expected {
    owner: usize,
    answer: Answer,
    entry: Regs,
}
thread_local! {
    static EXPECTED: Cell<Option<Expected>> = const { Cell::new(None) };
    static ZERO_ANSWER: Cell<Option<(usize, Answer)>> = const { Cell::new(None) };
}
fn start(cx: &mut SiteCx) -> i32 {
    EXPECTED.set(None);
    ZERO_ANSWER.set(None);
    let Some(check) = checking() else { return 0 };
    let answer = match Answer::compute(cx) {
        Ok(answer) => answer,
        Err(error) => {
            stats::call(COUNTER.0, Some(error));
            return 0;
        }
    };
    let owner = regs::ctx(cx) as usize;
    if check {
        stats::expect_exit(COUNTER.0);
        EXPECTED.set(Some(Expected { owner, answer, entry: Regs::of(cx) }));
        stats::call(COUNTER.0, None);
        return 0;
    }
    if answer.exit == ZERO {
        // The intervening error test falls through without changing state on every accepted call.
        ZERO_ANSWER.set(Some((owner, answer)));
        return 0;
    }
    answer.store(cx);
    stats::call(COUNTER.0, None);
    1
}
fn zero(cx: &mut SiteCx) -> i32 {
    if let Some((owner, answer)) = ZERO_ANSWER.take()
        && owner == regs::ctx(cx) as usize
    {
        answer.store(cx);
        stats::call(COUNTER.0, None);
        return 1;
    }
    0
}

fn compare(cx: &mut SiteCx, exit: u32) -> i32 {
    let Some(expected) = EXPECTED.take() else { return 0 };
    if expected.owner != regs::ctx(cx) as usize {
        EXPECTED.set(Some(expected));
        return 0;
    }
    let Expected { answer, entry, .. } = expected;
    let got = Regs::of(cx);
    let mut differs = false;
    let mut check = |field: &str, i: usize, want: u64, actual: u64| {
        if want != actual {
            differs = true;
            host_sys::log::info(&format!("bounds.rotation MISMATCH {field}[{i}] native {want:x} lifted {actual:x}"));
        }
    };
    check("exit", 0, answer.exit.into(), exit.into());
    for (i, axis) in answer.axis.into_iter().enumerate() {
        check("axis", i, axis, got.v[8 + i][0]);
    }
    if answer.exit == exit {
        check("scalar", 0, answer.scalar, got.v[if exit == ACOS { 0 } else { 4 }][0]);
        if exit == ZERO {
            for (i, word) in THRESHOLDS {
                check("threshold", i, word.into(), got.w(i).into());
            }
        }
    }
    for (i, word) in [(11, entry.v[11][0] as u32), (15, answer.frame_word), (18, entry.v[18][0] as u32)] {
        check("word", i, word.into(), (got.v[i][0] as u32).into());
    }
    for i in (19..=24).chain(26..=29).chain([31]) {
        check("preserved", i, entry.x[i], got.x[i]);
    }
    check("FPSR", 0, entry.fpsr, got.fpsr);
    for (slot, (at, word)) in answer.stores.into_iter().enumerate() {
        let actual = mem::span(at, 4).expect("resolved rotation spill").ld32(0).to_le_bytes();
        for (byte, (want, have)) in word.to_le_bytes().into_iter().zip(actual).enumerate() {
            check("frame byte", slot * 4 + byte, want.into(), have.into());
        }
    }
    stats::compare(COUNTER.0, differs);
    0
}

pub(super) fn install(mut sites: Vec<(&'static str, SiteFn)>, mode: Mode) -> Vec<(&'static str, SiteFn)> {
    sites.push((COUNTER.1, start));
    match mode {
        Mode::On => sites.push(("bounds.rotationZero", zero)),
        Mode::Check => {
            sites.push(("bounds.rotationAcosEnd", |cx| compare(cx, ACOS)));
            sites.push(("bounds.rotationZeroEnd", |cx| compare(cx, ZERO)));
        }
        Mode::Off => unreachable!("off installs no callbacks"),
    }
    sites
}

#[cfg(test)]
mod tests;
