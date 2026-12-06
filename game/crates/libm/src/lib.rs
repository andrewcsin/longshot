//! The SDK's maths exports, attached by symbol. Each call either writes its ABI result or leaves the context alone.
#![allow(unsafe_code)]

use host_sys::ctx::Ctx;
use native_hook::{
    Mode, mem,
    stats::{Lines, Local, Totals},
};
use std::cell::RefCell;
use std::sync::atomic::{AtomicBool, AtomicU8, Ordering::Relaxed};
use std::sync::{Mutex, OnceLock};

/// The exports by `call`'s index, in the order of maths.h. Only acos has a binary64 return. sincosf returns through two
/// pointers.
pub const EXPORTS: [&str; 15] = [
    "powf", "expf", "exp2f", "sinf", "cosf", "sincosf", "acos", "acosf", "atan2f", "logf", "log2f", "log10f", "atanf",
    "tanf", "asinf",
];
const SINCOS: usize = 5;
const ACOS: usize = 6;
// maths.h's LibmResult values followed by the host hook's outcomes.
const COUNTS: [&str; 15] = [
    "answered",
    "cpu",
    "fpcr",
    "trivial",
    "nan-input",
    "subnormal-input",
    "nan-output",
    "tiny-output",
    "off",
    "guest-range",
    "overlap",
    "lift-unavailable",
    "compared",
    "mismatch",
    "image",
];
const OFF: usize = 8;
const GUEST_RANGE: usize = 9;
const OVERLAP: usize = 10;
const LIFT_UNAVAILABLE: usize = 11;
const COMPARED: usize = 12;
const MISMATCH: usize = 13;
const IMAGE: usize = 14;
#[unsafe(export_name = "game_libm_active")]
static ACTIVE: AtomicU8 = AtomicU8::new(0);
static REPORTED: [AtomicBool; EXPORTS.len()] = [const { AtomicBool::new(false) }; EXPORTS.len()];
static STATS: Totals<{ EXPORTS.len() }, { COUNTS.len() }> = Totals::new();
static SETTINGS: OnceLock<(Mode, bool)> = OnceLock::new();

struct ThreadCounts(Local<{ EXPORTS.len() }, { COUNTS.len() }>);

impl Drop for ThreadCounts {
    fn drop(&mut self) {
        self.0.flush(&STATS);
    }
}

thread_local! {
    static LOCAL: RefCell<ThreadCounts> = const { RefCell::new(ThreadCounts(Local::new())) };
}

fn settings() -> (Mode, bool) {
    *SETTINGS.get_or_init(|| {
        let mode = native_hook::read_mode("HOS_NATIVE_LIBM");
        (mode, mode == Mode::Check || native_hook::switch_on("HOS_NATIVE_LIBM_LOG"))
    })
}

/// Enable the entry hooks before the first guest instruction. Off leaves the lifted enable byte zero.
pub fn install() {
    ACTIVE.store(u8::from(settings().0 != Mode::Off), Relaxed);
}

// A lifted back edge can poll and resume this guest thread on another host thread.
static CHECKING: Mutex<Vec<usize>> = Mutex::new(Vec::new());

struct Comparison(usize);

impl Comparison {
    fn enter(c: *mut Ctx) -> Option<Self> {
        let key = c as usize;
        let mut active = CHECKING.lock().unwrap_or_else(|e| e.into_inner());
        if active.contains(&key) {
            return None;
        }
        active.push(key);
        Some(Self(key))
    }
}

impl Drop for Comparison {
    fn drop(&mut self) {
        CHECKING.lock().unwrap_or_else(|e| e.into_inner()).retain(|&key| key != self.0);
    }
}

unsafe extern "C" {
    fn ls_libm_eval(id: u32, fpcr: u64, a: u64, b: u64, out: *mut u64) -> i32;
}

enum Output {
    Float,
    Double,
    Pair { addresses: [u64; 2], spans: [mem::Span; 2] },
}

impl Output {
    unsafe fn resolve(id: usize, c: *mut Ctx) -> Result<Self, usize> {
        if id != SINCOS {
            return Ok(if id == ACOS { Self::Double } else { Self::Float });
        }
        // SAFETY: the two pointer arguments are live on entry.
        let [a, b] = unsafe { [(*c).x[0], (*c).x[1]] };
        let spans = [mem::span(a, 4).ok_or(GUEST_RANGE)?, mem::span(b, 4).ok_or(GUEST_RANGE)?];
        let (base, end) = host_sys::info::image_span();
        if base < end && [a, b].iter().any(|&addr| addr < end && base < addr + 4) {
            return Err(IMAGE);
        }
        if mem::overlaps(a, 4, b, 4) {
            return Err(OVERLAP);
        }
        Ok(Self::Pair { addresses: [a, b], spans })
    }

    unsafe fn store(&self, c: *mut Ctx, values: [u64; 2]) {
        if let Self::Pair { addresses, spans } = self {
            for ((a, span), value) in addresses.iter().zip(spans).zip(values) {
                // SAFETY: resolve checked both four-byte ranges before writing either one.
                unsafe { span.ptr().cast::<u32>().write_unaligned(value as u32) };
                mem::mark(*a, 4);
            }
        } else {
            // SAFETY: scalar FP results define V0, with the higher bits zeroed.
            unsafe { (*c).vreg[0] = [values[0], 0] };
        }
    }

    unsafe fn read(&self, c: *mut Ctx) -> [u64; 2] {
        match self {
            Self::Pair { spans, .. } => spans.map(|s| u64::from(s.ld32(0))),
            // SAFETY: S0 or D0 is the ABI return value.
            Self::Float => [unsafe { (*c).vreg[0][0] } & u64::from(u32::MAX), 0],
            Self::Double => [unsafe { (*c).vreg[0][0] }, 0],
        }
    }
}

/// Handle an SDK entry. Zero continues the lift with untouched state.
///
/// # Safety
///
/// `c` is the current guest thread's context during the entry hook, with no live borrow across the lifted call.
/// `entry` is the address the builder resolved for this export.
pub unsafe fn call(c: *mut Ctx, entry: u64, export: u32) -> i32 {
    let id = export as usize;
    if id >= EXPORTS.len() || c.is_null() {
        return 0;
    }
    let (mode, count) = settings();
    // SAFETY: the caller supplies a live, exclusive guest context.
    unsafe { dispatch(c, entry, id, mode, count) }
}

unsafe fn dispatch(c: *mut Ctx, entry: u64, id: usize, mode: Mode, count: bool) -> i32 {
    let record = |reason, compared| {
        if count {
            let due = LOCAL.with_borrow_mut(|local| {
                let t = &mut local.0;
                t.count(id, reason, 1);
                if compared {
                    t.count(id, COMPARED, 1);
                }
                if t.call_done() {
                    t.flush(&STATS);
                    return STATS.log_due();
                }
                false
            });
            if due {
                log_totals();
            }
        }
    };
    if mode == Mode::Off {
        record(OFF, false);
        return 0;
    }
    let _comparison = if mode == Mode::Check {
        let Some(guard) = Comparison::enter(c) else { return 0 };
        Some(guard)
    } else {
        None
    };
    // SAFETY: read only the call arguments and FPCR, no reference lives across run_on.
    let (fpcr, a, b) = unsafe { ((*c).fpcr, (*c).vreg[0][0], (*c).vreg[1][0]) };
    let mut values = [0; 2];
    // SAFETY: valid export index, and two local output words. The dispatcher checks the CPU before any v3 code.
    let why = unsafe { ls_libm_eval(id as u32, fpcr, a, b, values.as_mut_ptr()) };
    if why != 0 {
        record(why as usize, false);
        return 0;
    }
    // SAFETY: same guest context. Both output ranges are checked before any write.
    let output = match unsafe { Output::resolve(id, c) } {
        Ok(o) => o,
        Err(why) => {
            record(why, false);
            return 0;
        }
    };
    if mode == Mode::Check {
        // SAFETY: the entry was resolved by the lift and c is this invocation's guest context.
        let ran = unsafe { host_sys::call::run_on(c, entry) };
        if !ran {
            record(LIFT_UNAVAILABLE, false);
            return 0;
        }
        // SAFETY: the lifted result is live. Native outputs stayed in local storage.
        let got = unsafe { output.read(c) };
        if got != values {
            // (in the thread's table with this call's comparison, so a flushed total never has more mismatches than
            // comparisons)
            if count {
                LOCAL.with_borrow_mut(|local| local.0.count(id, MISMATCH, 1));
            }
            if !REPORTED[id].swap(true, Relaxed) {
                let (input, native, lifted) = match id {
                    ACOS => (format!("{a:016x}"), format!("{:016x}", values[0]), format!("{:016x}", got[0])),
                    SINCOS => (
                        format!("{:08x}", a as u32),
                        format!("{:08x} {:08x}", values[0], values[1]),
                        format!("{:08x} {:08x}", got[0], got[1]),
                    ),
                    _ => {
                        let input = if id == 0 || id == 8 {
                            format!("{:08x} {:08x}", a as u32, b as u32)
                        } else {
                            format!("{:08x}", a as u32)
                        };
                        (input, format!("{:08x}", values[0]), format!("{:08x}", got[0]))
                    }
                };
                host_sys::log::warn(&format!(
                    "libm: {} mismatch fpcr={fpcr:#x} input={input} native={native} lifted={lifted}",
                    EXPORTS[id]
                ));
            }
        }
    } else {
        // SAFETY: the output was resolved for this call.
        unsafe { output.store(c, values) };
    }
    record(0, mode == Mode::Check);
    1
}

/// Per-export shutdown counts. A comparison counts as an answer, with the lifted result kept.
pub fn end() {
    LOCAL.with_borrow_mut(|local| local.0.flush(&STATS));
    if settings().1 {
        log_totals();
    }
}

fn log_totals() {
    let mut lines = Lines::new("libm".into());
    for (id, name) in EXPORTS.iter().enumerate() {
        let counts = COUNTS
            .iter()
            .enumerate()
            .filter_map(|(i, label)| {
                let n = STATS.get(id, i);
                (n != 0).then(|| format!("{label} {n}"))
            })
            .collect::<Vec<_>>();
        if !counts.is_empty() {
            lines.push(&format!(" {name}: {}", counts.join(", ")));
        }
    }
    lines.end("");
}

#[cfg(test)]
mod tests;
