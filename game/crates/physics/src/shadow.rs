//! Check mode's private memory: while a checked call's kernel runs, every guest range it is given resolves into a copy
//! of the guest's bytes taken for this call, never into the guest's own memory. The kernel's stores land in those
//! copies; the lifted routine then runs on memory the kernel never touched, and its bytes are compared with the
//! copies'.
//!
//! The regions the routine may write (from its arguments) are copied first; the kernel's stores go to them. Any other
//! range is copied when the kernel first asks for it, with the regions' copies laid over it where it meets them (a
//! kernel reads its inputs before it stores anything, so an input over an output reads as the call found it). A store
//! through such an input's copy, rather than through a region's, never reaches the compare: it is reported as a store
//! outside the regions. A region that cannot be copied is refused (the kernel declines if it needs it), and the call
//! is not counted as compared.

use core::cell::RefCell;

/// The largest range copied on a kernel's request (a larger one is refused: the kernel declines).
const LARGEST: u64 = 1 << 24;

/// A copy of guest bytes: where, as the call found them, as the kernel left them.
struct Window {
    at: u64,
    entry: Box<[u8]>,
    now: Box<[u8]>,
    /// A copy of regions the routine may write (else an input's).
    region: bool,
}

impl Window {
    fn end(&self) -> u64 {
        self.at + self.now.len() as u64
    }
}

/// The running checked call's copies.
pub(crate) struct Shadow {
    windows: Vec<Window>,
    /// The regions the routine may write that could not be copied: refused.
    blocked: Vec<(u64, u64)>,
}

thread_local! {
    static SHADOW: RefCell<Option<Shadow>> = const { RefCell::new(None) };
}

/// The guest bytes `[a, a + n)` as they stand, by a copy that never faults.
fn copy(a: u64, n: u64) -> Option<Box<[u8]>> {
    let n = usize::try_from(n).ok()?;
    let mut b = vec![0u8; n].into_boxed_slice();
    host_sys::mem::copy_out(a, &mut b).then_some(b)
}

/// The regions `[(at, n)]` copied (merged where they meet) and made the running call's: from here until
/// [`end`], [`resolve`] answers from the copies. Whether every region could be copied.
pub(crate) fn begin(regions: &[(u64, u64)]) -> bool {
    let mut spans: Vec<(u64, u64)> =
        regions.iter().filter(|r| r.1 != 0).map(|&(a, n)| (a, a.saturating_add(n))).collect();
    spans.sort_unstable();
    let mut merged: Vec<(u64, u64)> = Vec::new();
    for (lo, hi) in spans {
        match merged.last_mut() {
            Some(m) if lo <= m.1 => m.1 = m.1.max(hi),
            _ => merged.push((lo, hi)),
        }
    }
    let mut s = Shadow { windows: Vec::new(), blocked: Vec::new() };
    let mut all = true;
    for (lo, hi) in merged {
        if let Some(b) = copy(lo, hi - lo) {
            s.windows.push(Window { at: lo, entry: b.clone(), now: b, region: true });
            continue;
        }
        // (at a mapping's edge: each region alone, those that can be copied kept)
        for &(a, n) in regions.iter().filter(|&&(a, n)| n != 0 && lo <= a && a + n <= hi) {
            if s.windows.iter().any(|w| a < w.end() && w.at < a + n)
                || s.blocked.iter().any(|&(b, m)| a < b + m && b < a + n)
            {
                continue;
            }
            match copy(a, n) {
                Some(b) => s.windows.push(Window { at: a, entry: b.clone(), now: b, region: true }),
                None => {
                    s.blocked.push((a, n));
                    all = false;
                }
            }
        }
    }
    SHADOW.with_borrow_mut(|x| *x = Some(s));
    all
}

/// Whether a checked call's kernel is running on this thread (its ranges resolve into copies).
pub(crate) fn active() -> bool {
    SHADOW.with_borrow(Option::is_some)
}

/// The host pointer of `[a, a + n)` in the running call's copies: inside a copy, that copy; else a new copy, the
/// copies it meets laid over it; `None` for a range that meets a refused region or cannot be copied.
pub(crate) fn resolve(a: u64, n: u64) -> Option<*mut u8> {
    let end = a.checked_add(n)?;
    native_hook::mem::host(a, n)?;
    SHADOW.with_borrow_mut(|x| {
        let s = x.as_mut()?;
        if s.blocked.iter().any(|&(b, m)| a < b + m && b < end) {
            return None;
        }
        if let Some(w) = s.windows.iter_mut().find(|w| w.at <= a && end <= w.end()) {
            // (inside the copy: off + n <= its length)
            return Some(w.now.as_mut_ptr().wrapping_add((a - w.at) as usize));
        }
        if n > LARGEST {
            return None;
        }
        let mut b = copy(a, n)?;
        for w in s.windows.iter().filter(|w| a < w.end() && w.at < end) {
            let (lo, hi) = (a.max(w.at), end.min(w.end()));
            b[(lo - a) as usize..(hi - a) as usize].copy_from_slice(&w.now[(lo - w.at) as usize..(hi - w.at) as usize]);
        }
        let mut w = Window { at: a, entry: b.clone(), now: b, region: false };
        let p = w.now.as_mut_ptr();
        s.windows.push(w);
        Some(p)
    })
}

/// What the running call's kernel left.
pub(crate) struct Left {
    /// Each region's bytes as the copies hold them (`None`: not copied).
    pub regions: Vec<Option<Vec<u8>>>,
    /// The first byte the kernel changed through an input's copy rather than a region's (outside the regions, or a
    /// store that would not reach them), if any.
    pub outside: Option<u64>,
    /// The first byte the kernel changed anywhere, if any.
    pub changed: Option<u64>,
}

/// What the running call's kernel left in the copies of `regions`; the copies are dropped.
pub(crate) fn end(regions: &[(u64, u64)]) -> Left {
    let s = SHADOW.with_borrow_mut(Option::take);
    let Some(s) = s else {
        return Left { regions: regions.iter().map(|_| None).collect(), outside: None, changed: None };
    };
    let bytes = regions
        .iter()
        .map(|&(a, n)| {
            let w = s.windows.iter().find(|w| w.at <= a && a + n <= w.end())?;
            let off = (a - w.at) as usize;
            Some(w.now[off..off + n as usize].to_vec())
        })
        .collect();
    let (mut outside, mut changed) = (None, None);
    for w in &s.windows {
        for (i, (e, k)) in w.entry.iter().zip(w.now.iter()).enumerate() {
            if e == k {
                continue;
            }
            let at = w.at + i as u64;
            changed = changed.or(Some(at));
            if outside.is_none() && !w.region {
                outside = Some(at);
            }
        }
    }
    Left { regions: bytes, outside, changed }
}

/// The running call's copies dropped, nothing kept (a test's reset).
#[cfg(test)]
pub(crate) fn reset() {
    SHADOW.with_borrow_mut(|x| *x = None);
}
