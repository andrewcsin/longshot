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

const OBJECT_BYTES: usize = ROT_OBJECT_WORD + 4 - ROT_PREVIOUS;
const SPILL_FIRST: usize = ROT_SPILLS[1].0;
const SPILL_BYTES: usize = ROT_SPILLS[0].0 + 4 - SPILL_FIRST;
#[cold]
fn read_object_fields(at: u64, bytes: &mut [u8; OBJECT_BYTES]) -> Result<(), Error> {
    for start in [0, ROT_LATEST - ROT_PREVIOUS] {
        for row in 0..3 {
            let off = start + row * 16;
            bytes[off..off + 12].copy_from_slice(&input::read::<12>(at, off)?);
        }
    }
    bytes[OBJECT_BYTES - 4..].copy_from_slice(&input::read::<4>(at, OBJECT_BYTES - 4)?);
    Ok(())
}

#[inline]
fn protected(at: u64, size: u64, (base, end): (u64, u64)) -> bool {
    (end > base && mem::overlaps(at, size, base, end - base)) || mem::overlaps(at, size, ROT_EPSILON, 8)
}

#[cold]
fn separate_spills(sp: u64, object: u64, image: (u64, u64)) -> Result<[*mut u8; 3], Error> {
    let mut ptrs = [core::ptr::null_mut(); 3];
    for (ptr, (off, _)) in ptrs.iter_mut().zip(ROT_SPILLS) {
        let at = sp.checked_add(off as u64).ok_or(Error::Range)?;
        *ptr = mem::host(at, 4).ok_or(Error::Range)?;
        if protected(at, 4, image) {
            return Err(Error::Image);
        }
        if mem::overlaps(at, 4, object, OBJECT_BYTES as u64) {
            return Err(Error::Alias);
        }
    }
    Ok(ptrs)
}

#[inline(always)]
fn scalar_registers<const N: usize>(dest: &mut [[u64; 2]], src: &[u64; N]) {
    #[cfg(all(target_arch = "x86_64", target_feature = "avx2"))]
    {
        use core::arch::x86_64::*;
        // Each pair of 64-bit scalars becomes two complete 128-bit registers.
        for (d, s) in dest.as_chunks_mut::<2>().0.iter_mut().zip(src.as_chunks::<2>().0) {
            // SAFETY: the two-element chunks cover the unaligned 16-byte load and 32-byte store.
            unsafe {
                let pair = _mm_loadu_si128(s.as_ptr().cast());
                let zero = _mm_setzero_si128();
                let wide = _mm256_set_m128i(_mm_unpackhi_epi64(pair, zero), _mm_unpacklo_epi64(pair, zero));
                _mm256_storeu_si256(d.as_mut_ptr().cast(), wide);
            }
        }
        const {
            assert!(N.is_multiple_of(2));
        }
    }
    #[cfg(not(all(target_arch = "x86_64", target_feature = "avx2")))]
    for (d, &s) in dest.iter_mut().zip(src) {
        *d = [s, 0];
    }
}
struct Answer {
    args: Args,
    result: ResultBits,
    frame_word: u32,
    less: bool,
    equal: bool,
    sp: u64,
    destinations: [*mut u8; 3],
    spills: [u32; 3],
}
impl Answer {
    #[inline(always)]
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
        if error & 1 != 0 {
            return Err(Error::Path);
        }
        let at = object.checked_add(ROT_PREVIOUS as u64).ok_or(Error::Range)?;
        let mut object_bytes = [0; OBJECT_BYTES];
        if input::copy(at, &mut object_bytes).is_err() {
            read_object_fields(at, &mut object_bytes)?;
        }
        let words = object_bytes.as_chunks::<4>().0;
        if u32::from_le_bytes(words[OBJECT_BYTES / 4 - 1]) & 0x7fff_ffff > f32::INFINITY.to_bits() {
            return Err(Error::Path);
        }
        let frame_word = u32::from_le_bytes(input::read(sp, ROT_FRAME_WORD)?);
        let first = sp.checked_add(SPILL_FIRST as u64).ok_or(Error::Range)?;
        let image = host_sys::info::image_span();
        let destinations = if let Some(p) = mem::host(first, SPILL_BYTES as u64)
            && !protected(first, SPILL_BYTES as u64, image)
            && !mem::overlaps(first, SPILL_BYTES as u64, at, OBJECT_BYTES as u64)
        {
            [p.wrapping_add(ROT_SPILLS[0].0 - SPILL_FIRST), p, p.wrapping_add(ROT_SPILLS[2].0 - SPILL_FIRST)]
        } else {
            separate_spills(sp, at, image)?
        };
        // Each 3-by-3 matrix occupies three padded rows. Match the rows once;
        // evaluating an indexed gather for each scalar also repeats the row arithmetic.
        let matrix = |rows: &[[u8; 4]]| {
            let [a, b, c, _, d, e, f, _, g, h, i, ..] = rows else { unreachable!() };
            [
                u32::from_le_bytes(*a),
                u32::from_le_bytes(*b),
                u32::from_le_bytes(*c),
                u32::from_le_bytes(*d),
                u32::from_le_bytes(*e),
                u32::from_le_bytes(*f),
                u32::from_le_bytes(*g),
                u32::from_le_bytes(*h),
                u32::from_le_bytes(*i),
            ]
        };
        let epsilon = u64::from_le_bytes(input::read(ROT_EPSILON, 0)?);
        let args = Args {
            previous: matrix(words),
            latest: matrix(&words[(ROT_LATEST - ROT_PREVIOUS) / 4..]),
            epsilon,
            fz: ((fpcr >> 24) & 1) as i32,
        };
        let mut result = ResultBits::default();
        #[cfg(test)]
        let kernel = KERNEL.get();
        #[cfg(not(test))]
        let kernel = bounds_rot_80021ca0;
        // At the float control the kernel's proof had (native_hook::fp), the caller's put back after.
        let done = native_hook::fp::at_default(|| {
            // SAFETY: both C-layout structures are local and the kernel writes only result.
            unsafe { kernel(&args, &mut result) }
        });
        if done == 0 {
            return Err(Error::Float);
        }
        if !matches!(result.ends, ACOS | ZERO) {
            return Err(Error::Other);
        }
        let spills =
            [lanes[ROT_SPILLS[0].1][0] as u32, lanes[ROT_SPILLS[1].1][0] as u32, lanes[ROT_SPILLS[2].1][0] as u32];
        // The kernel selects ZERO exactly when the magnitude exceeds one.
        // The comparison against the signed unit therefore needs just the equality bit.
        let equal = result.w & !(1u64 << 63) == 1.0f64.to_bits();
        let less = if result.negative != 0 { result.ends == ZERO } else { result.ends == ACOS && !equal };
        Ok(Self { args, result, frame_word, sp, destinations, spills, less, equal })
    }
    #[inline(always)]
    fn registers(&self, ints: &mut [u64; 32], v: &mut [[u64; 2]; 32]) {
        let args = &self.args;
        let result = &self.result;
        let neg = result.negative != 0;
        let scaled = result.axis_scaled != 0;
        let one = 1.0f64.to_bits();
        let inf = f64::INFINITY.to_bits();
        let widen = |bits| f64::from(f32::from_bits(bits)).to_bits();
        let [x, y, z] = [result.x, result.y, result.z];
        let axis_scale = if scaled { result.axis_inv } else { result.axis_len };
        let cosine = if neg && result.ends == ACOS { result.w ^ (1 << 63) } else { result.w };
        let saved = self.spills[1];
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
            self.frame_word.into(),
            widen(args.latest[3]),
            widen(args.latest[2]),
        ]);
        scalar_registers(&mut v[..18], &working);
        scalar_registers(
            &mut v[24..28],
            &[widen(args.previous[3]), widen(args.previous[2]), widen(args.previous[6]), widen(args.previous[5])],
        );
        #[cfg(test)]
        if CORRUPT_UPPER.get() {
            v[8][1] ^= 1;
        }
        for (i, word) in THRESHOLDS {
            ints[i] = word.into();
        }
        ints[10] = if result.q_scaled != 0 || scaled { inf } else { ROT_EPSILON_PAGE };
    }
    #[inline(always)]
    fn store(&self, cx: &mut SiteCx) {
        let c = regs::ctx(cx);
        for (ptr, word) in self.destinations.into_iter().zip(self.spills) {
            // SAFETY: compute checked each four-byte destination before the first store.
            unsafe { ptr.cast::<u32>().write_unaligned(word) };
        }
        // SAFETY: only these register fields of the current guest thread are borrowed.
        unsafe {
            self.registers(&mut (*c).x, &mut (*c).vreg);
            (*c).n = u8::from(self.less);
            (*c).z = u8::from(self.equal);
            (*c).c = u8::from(!self.less);
            (*c).v = 0;
        }
        // The write watch marks pages. Both endpoints are written and the span is shorter than one page.
        mem::mark(self.sp + SPILL_FIRST as u64, SPILL_BYTES as u64);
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
        regs.nzcv = if answer.less {
            8
        } else if answer.equal {
            6
        } else {
            2
        };
        EXPECTED.set(Some(Expected { owner, answer, regs }));
        stats::call(COUNTER.0, None);
        return 0;
    }
    if answer.result.ends == ZERO {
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
    check("exit", 0, answer.result.ends.into(), exit.into());
    check("NZCV", 0, regs.nzcv.into(), got.nzcv.into());
    for (slot, word) in answer.spills.into_iter().enumerate() {
        // Not compared where the guest has no memory behind the spill now.
        let mut actual = [0; 4];
        let Some(at) = answer.sp.checked_add(ROT_SPILLS[slot].0 as u64) else { continue };
        if !input::snapshot(at, &mut actual) {
            continue;
        }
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
