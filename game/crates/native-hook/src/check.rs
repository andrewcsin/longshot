//! Check mode's parts: the kernel runs into copies of the memory it writes (in a scratch of the thread's), the lifted code
//! runs for real, and the two are compared: the copies byte by byte ([`Part`]), and what a caller can see of the
//! registers ([`seen_diff`], [`kept_diff`]). A difference is said in words (`<what> byte <i>: host <xx> lifted <yy>`,
//! `x<r> host ... lifted ...`, `FPSR host ... lifted ...`), for the log's first-mismatch line.

use core::cell::RefCell;

use crate::regs::Regs;

/// A thread's scratch for the copies: made at its first use, never moved until the thread ends. An area keeps one in a
/// `thread_local!` of its own (`static SCRATCH: Scratch = const { Scratch::new() };`), so another area's copies on the
/// same thread never share it.
pub struct Scratch(RefCell<Vec<u8>>);

impl Scratch {
    /// An empty scratch (made at its first [`Scratch::get`]).
    #[must_use]
    pub const fn new() -> Self {
        Self(RefCell::new(Vec::new()))
    }

    /// The scratch's host pointer: `len` zeroed bytes made at the first call (the scratch is never moved or grown
    /// after).
    ///
    /// # Panics
    ///
    /// When `len` is not the first call's (an area's scratch has one size).
    pub fn get(&self, len: usize) -> *mut u8 {
        let mut s = self.0.borrow_mut();
        if s.is_empty() {
            s.resize(len, 0);
        }
        assert_eq!(s.len(), len, "native-hook: a scratch asked for another size than its first");
        s.as_mut_ptr()
    }
}

impl Default for Scratch {
    fn default() -> Self {
        Self::new()
    }
}

/// A region the call writes and its copy.
#[derive(Clone, Copy)]
pub struct Part {
    /// The guest's bytes (host pointer).
    pub real: *mut u8,
    /// The copy, in the scratch.
    pub buf: *mut u8,
    /// The bytes of each.
    pub n: usize,
    /// What the bytes are, for a mismatch's words.
    pub what: &'static str,
    /// The bytes of one of its records (a mismatch is said as `<what> <record> byte <i>`), or 0: the region is said as
    /// one (`<what> byte <i>`).
    pub unit: usize,
}

impl Part {
    /// The guest bytes `[a, a + n)` (`real` their host pointer) copied into the scratch `buf` at `at`, as a part said as
    /// `what`: `None` (not compared) when they do not fit in the scratch's `len` bytes or cannot be read (a page with no
    /// memory behind it now).
    ///
    /// # Safety
    ///
    /// `buf` is writable for `len` bytes; `real` is the host pointer of `[a, a + n)`.
    pub unsafe fn copy(
        buf: *mut u8,
        len: u64,
        a: u64,
        real: *mut u8,
        n: u64,
        at: u64,
        what: &'static str,
    ) -> Option<Part> {
        if at.checked_add(n).is_none_or(|end| end > len) {
            return None;
        }
        // SAFETY: the scratch is `len` bytes and [at, at + n) is inside it.
        let dst = unsafe { core::slice::from_raw_parts_mut(buf.add(at as usize), n as usize) };
        if !host_sys::mem::copy_out(a, dst) {
            return None;
        }
        // SAFETY: as above.
        Some(Part { real, buf: unsafe { buf.add(at as usize) }, n: n as usize, what, unit: 0 })
    }

    /// The first difference between the copy and the guest's bytes, in words.
    ///
    /// # Safety
    ///
    /// `real` and `buf` are readable for `n` bytes, and nothing writes them meanwhile.
    #[must_use]
    pub unsafe fn diff(&self) -> Option<String> {
        // SAFETY: the caller's.
        let (a, b) = unsafe { (bytes(self.buf, 0, self.n), bytes(self.real, 0, self.n)) };
        let i = (0..self.n).find(|&i| a[i] != b[i])?;
        Some(match (i.checked_div(self.unit), i.checked_rem(self.unit)) {
            (Some(rec), Some(at)) => format!("{} {rec} byte {at}: host {:02x} lifted {:02x}", self.what, a[i], b[i]),
            _ => format!("{} byte {i}: host {:02x} lifted {:02x}", self.what, a[i], b[i]),
        })
    }

    /// The first difference among the records `keep` takes (by number, `0..n / unit`), in words: the records the copy
    /// holds, when the call wrote only those.
    ///
    /// # Safety
    ///
    /// As [`Part::diff`]; `unit` is not 0.
    #[must_use]
    pub unsafe fn diff_records(&self, keep: impl Fn(usize) -> bool) -> Option<String> {
        let u = self.unit;
        for rec in (0..self.n / u).filter(|&r| keep(r)) {
            // SAFETY: both hold the record (n bytes each).
            let (a, b) = unsafe { (bytes(self.buf, u * rec, u), bytes(self.real, u * rec, u)) };
            if let Some(i) = (0..u).find(|&i| a[i] != b[i]) {
                return Some(format!("{} {rec} byte {i}: host {:02x} lifted {:02x}", self.what, a[i], b[i]));
            }
        }
        None
    }
}

/// `n` bytes at `p + at`.
///
/// # Safety
///
/// `p` is readable for `at + n` bytes, and nothing writes them while the slice lives.
unsafe fn bytes<'a>(p: *const u8, at: usize, n: usize) -> &'a [u8] {
    // SAFETY: the caller's.
    unsafe { core::slice::from_raw_parts(p.add(at), n) }
}

fn vdiff(r: usize, want: &Regs, got: &Regs) -> String {
    format!("v{r} host {:016x}{:016x} lifted {:016x}{:016x}", want.v[r][1], want.v[r][0], got.v[r][1], got.v[r][0])
}

/// A whole function's answer (`want`) against the lifted code's (`got`), as a caller sees them: x19-x29, the stack
/// pointer, the low halves of v8-v15 (the callee-saved registers), every bit of the v registers in `keep` (a mask: the
/// v registers the function hands back), FPSR. Nothing else: not x0-x18, so a routine that hands back an integer (in
/// x0, or what it leaves in x8) has it compared by its area (as [`kept_diff`]'s `xs` does), and not NZCV, which a
/// caller does not read after a call.
#[must_use]
pub fn seen_diff(want: &Regs, got: &Regs, keep: u32) -> Option<String> {
    seen_differences(want, got, keep).next()
}

/// Every difference visible to the caller of a whole function, in the same order as `seen_diff`.
pub fn seen_differences<'a>(want: &'a Regs, got: &'a Regs, keep: u32) -> impl Iterator<Item = String> + 'a {
    differences(want, got, (0x7ff << 19) | (1 << 31), keep, 0xff << 8)
}

/// A stretch inside a routine (a loop): what the hook hands back (the x registers in `xs`, every bit of the v registers
/// in `vs`) against the lifted code's, and FPSR. Nothing else is compared, NZCV included, and [`Regs::store`] hands
/// back no flags: at the jump's target they are the site's, not the loop's last compare's. The area must know that the
/// code at the target sets the flags before it reads any (and pin it down with the site's `guards`), or compare and
/// hand back NZCV itself.
#[must_use]
pub fn kept_diff(want: &Regs, got: &Regs, xs: u32, vs: u32) -> Option<String> {
    kept_differences(want, got, xs, vs).next()
}

/// Every selected whole-register difference and FPSR at a stretch's exit.
pub fn kept_differences<'a>(want: &'a Regs, got: &'a Regs, xs: u32, vs: u32) -> impl Iterator<Item = String> + 'a {
    differences(want, got, xs, vs, 0)
}

fn differences<'a>(want: &'a Regs, got: &'a Regs, xs: u32, vs: u32, low: u32) -> impl Iterator<Item = String> + 'a {
    let integers = (0..32)
        .filter(move |&i| xs >> i & 1 != 0 && want.x[i] != got.x[i])
        .map(move |i| format!("x{i} host {:#x} lifted {:#x}", want.x[i], got.x[i]));
    let vectors = (0..32)
        .filter(move |&i| vs >> i & 1 != 0 && want.v[i] != got.v[i] || low >> i & 1 != 0 && want.v[i][0] != got.v[i][0])
        .map(move |i| vdiff(i, want, got));
    integers.chain(vectors).chain(core::iter::once_with(move || fpsr_diff(want, got)).flatten())
}

/// FPSR, the answer's against the lifted code's.
#[must_use]
pub fn fpsr_diff(want: &Regs, got: &Regs) -> Option<String> {
    (want.fpsr != got.fpsr).then(|| format!("FPSR host {:#x} lifted {:#x}", want.fpsr, got.fpsr))
}
