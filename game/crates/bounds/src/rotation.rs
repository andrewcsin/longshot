//! Relative rotation of two transform-history samples.
use super::{Error, ROTATION_COUNTER as COUNTER, ab_off, input, layout::rotation::*, stats};
use crate::ffi::{RotationArgs as Args, RotationResult as ResultBits};
use core::cell::Cell;
use game_sites::{SiteCx, SiteFn};
use native_hook::{Mode, Regs, mem, regs};

const ACOS: u32 = 1;
const ZERO: u32 = 2;
unsafe extern "C" {
    fn bounds_rot_80021ca0(args: &Args, result: &mut ResultBits) -> i32;
}
#[cfg(test)]
type Kernel = unsafe extern "C" fn(&Args, &mut ResultBits) -> i32;
#[cfg(test)]
thread_local! {
    static CORRUPT_UPPER: Cell<bool> = const { Cell::new(false) };
    static KERNEL: Cell<Kernel> = const { Cell::new(bounds_rot_80021ca0) };
}

struct Answer {
    exit: u32,
    lanes: [u64; 18],
    converted: [u64; 4],
    scale_source: u64,
    nzcv: u32,
    stores: [(u64, u32, *mut u8); 3],
}
impl Answer {
    fn compute(cx: &mut SiteCx) -> Result<Self, Error> {
        if !super::stock(COUNTER.0) {
            return Err(Error::Patch);
        }
        let c = regs::ctx(cx);
        // SAFETY: these guest register fields belong to the executing thread throughout the site.
        let (fpcr, sp, object, error, lanes) = unsafe { ((*c).fpcr, (*c).x[31], (*c).x[24], (*c).x[9], &(*c).vreg) };
        if fpcr & regs::FPCR_NOT_PLAIN != 0 {
            return Err(Error::Gate);
        }
        if error & 1 != 0
            || u32::from_le_bytes(input::read(object, ROT_OBJECT_WORD)?) & 0x7fff_ffff > f32::INFINITY.to_bits()
        {
            return Err(Error::Path);
        }
        let frame_word = u32::from_le_bytes(input::read(sp, ROT_FRAME_WORD)?);
        let mut stores = [(0, 0, core::ptr::null_mut()); 3];
        let (base, end) = host_sys::info::image_span();
        for (store, (offset, source)) in stores.iter_mut().zip(ROT_SPILLS) {
            let ptr = mem::host(sp.checked_add(offset as u64).ok_or(Error::Range)?, 4).ok_or(Error::Range)?;
            let at = sp + offset as u64;
            if end > base && mem::overlaps(at, 4, base, end - base) || mem::overlaps(at, 4, ROT_EPSILON, 8) {
                return Err(Error::Image);
            }
            if mem::overlaps(at, 4, object + ROT_PREVIOUS as u64, (ROT_OBJECT_WORD + 4 - ROT_PREVIOUS) as u64) {
                return Err(Error::Alias);
            }
            *store = (at, lanes[source][0] as u32, ptr);
        }
        let matrix = |offset| {
            let mut words = [0; 9];
            for (i, row) in words.as_chunks_mut::<3>().0.iter_mut().enumerate() {
                let data = input::read::<12>(object, offset + i * 16)?;
                for (word, bytes) in row.iter_mut().zip(data.as_chunks::<4>().0) {
                    *word = u32::from_le_bytes(*bytes);
                }
            }
            Ok::<_, Error>(words)
        };
        let args = Args {
            previous: matrix(ROT_PREVIOUS)?,
            latest: matrix(ROT_LATEST)?,
            epsilon: u64::from_le_bytes(input::read(ROT_EPSILON, 0)?),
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
        if !matches!(result.ends, ACOS | ZERO) {
            return Err(Error::Other);
        }
        let neg = result.negative != 0;
        let scaled = result.axis_scaled != 0;
        let one = 1.0f64.to_bits();
        let inf = f64::INFINITY.to_bits();
        let widen = |bits| f64::from(f32::from_bits(bits)).to_bits();
        let [x, y, z] = [result.x, result.y, result.z];
        let axis_scale = if scaled { result.axis_inv } else { result.axis_len };
        let cosine = if neg && result.ends == ACOS { result.w ^ (1 << 63) } else { result.w };
        let saved = stores[1].1;
        let mut working = [0; 18];
        working[..8].copy_from_slice(&[
            cosine,
            if neg { (-1.0f64).to_bits() } else { z },
            if neg && scaled { y ^ (1 << 63) } else { y },
            if neg { one } else { x },
            if neg && result.ends == ACOS { axis_scale } else { 0 },
            match (neg, scaled) {
                (_, false) => args.epsilon,
                (true, true) => inf,
                (false, true) => result.axis_inv,
            },
            if neg { one } else { result.axis_len },
            if neg { widen(args.latest[1]) } else { one },
        ]);
        working[8..11].copy_from_slice(&result.axis);
        working[11..].copy_from_slice(&[
            saved.into(),
            0.25f64.to_bits(),
            widen(args.latest[6]),
            widen(args.latest[7]),
            frame_word.into(),
            widen(args.latest[3]),
            widen(args.latest[2]),
        ]);
        let w = f64::from_bits(result.w);
        let bound = if neg { -1.0 } else { 1.0 };
        let nzcv = if w == bound {
            6
        } else if w < bound {
            8
        } else {
            2
        };
        Ok(Self {
            exit: result.ends,
            lanes: working,
            stores,
            nzcv,
            converted: [3, 2, 6, 5].map(|i| widen(args.previous[i])),
            scale_source: if result.q_scaled != 0 || scaled { inf } else { ROT_EPSILON_PAGE },
        })
    }
    fn registers(&self, x: &mut [u64; 32], v: &mut [[u64; 2]; 32]) {
        for (dest, bits) in v[..18].iter_mut().zip(self.lanes) {
            *dest = [bits, 0];
        }
        for (dest, bits) in v[24..28].iter_mut().zip(self.converted) {
            *dest = [bits, 0];
        }
        #[cfg(test)]
        if CORRUPT_UPPER.get() {
            v[8][1] ^= 1;
        }
        for (i, word) in THRESHOLDS {
            x[i] = word.into();
        }
        x[10] = self.scale_source;
    }
    fn store(&self, cx: &mut SiteCx) {
        let c = regs::ctx(cx);
        for &(at, word, ptr) in &self.stores {
            // SAFETY: compute checked each four-byte destination before the first store.
            unsafe { ptr.cast::<u32>().write_unaligned(word) };
            mem::mark(at, 4);
        }
        // SAFETY: only these register fields of the current guest thread are borrowed.
        unsafe {
            self.registers(&mut (*c).x, &mut (*c).vreg);
            (*c).n = (self.nzcv >> 3 & 1) as u8;
            (*c).z = (self.nzcv >> 2 & 1) as u8;
            (*c).c = (self.nzcv >> 1 & 1) as u8;
            (*c).v = (self.nzcv & 1) as u8;
        }
    }
}

struct Expected {
    owner: usize,
    answer: Answer,
    regs: Regs,
}
thread_local! {
    static EXPECTED: Cell<Option<Expected>> = const { Cell::new(None) };
    static ZERO_ANSWER: Cell<Option<(usize, Answer)>> = const { Cell::new(None) };
}
fn start<const CHECK: bool>(cx: &mut SiteCx) -> i32 {
    if CHECK {
        EXPECTED.set(None);
    }
    ZERO_ANSWER.set(None);
    let answer = match Answer::compute(cx) {
        Ok(answer) => answer,
        Err(error) => {
            stats::call(COUNTER.0, Some(error));
            return 0;
        }
    };
    let owner = regs::ctx(cx) as usize;
    if CHECK {
        stats::expect_exit(COUNTER.0);
        let mut regs = Regs::of(cx);
        answer.registers(&mut regs.x, &mut regs.v);
        regs.nzcv = answer.nzcv;
        EXPECTED.set(Some(Expected { owner, answer, regs }));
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
    let Expected { answer, regs, .. } = expected;
    let got = Regs::of(cx);
    let mut differs = false;
    let mut check = |field: &str, i: usize, want: u64, actual: u64| {
        if want != actual {
            differs = true;
            host_sys::log::info(&format!("bounds.rotation MISMATCH {field}[{i}] native {want:x} lifted {actual:x}"));
        }
    };
    check("exit", 0, answer.exit.into(), exit.into());
    check("NZCV", 0, regs.nzcv.into(), got.nzcv.into());
    for (slot, (at, word, _)) in answer.stores.into_iter().enumerate() {
        let Ok(actual) = input::read::<4>(at, 0) else {
            check("unreadable spill", slot, at, u64::MAX);
            continue;
        };
        for (byte, (want, have)) in word.to_le_bytes().into_iter().zip(actual).enumerate() {
            check("frame byte", slot * 4 + byte, want.into(), have.into());
        }
    }
    for difference in native_hook::check::kept_differences(&regs, &got, u32::MAX, u32::MAX) {
        differs = true;
        host_sys::log::info(&format!("bounds.rotation MISMATCH {difference}"));
    }
    stats::compare(COUNTER.0, differs);
    0
}

pub(super) fn install(mut sites: Vec<(&'static str, SiteFn)>, mode: Mode, ab: bool) -> Vec<(&'static str, SiteFn)> {
    sites.push((
        COUNTER.1,
        if mode == Mode::Check {
            start::<true>
        } else if ab {
            |cx| {
                if ab_off() {
                    ZERO_ANSWER.set(None);
                    0
                } else {
                    start::<false>(cx)
                }
            }
        } else {
            start::<false>
        },
    ));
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
