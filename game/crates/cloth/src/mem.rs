//! Guest memory as the kernels take it: host pointers of whole guest ranges, checked once a call.
//!
//! The kernels read and write through host pointers into the host's window over the guest's memory (mapped once, never
//! moved). A hook resolves every range a kernel may touch before it runs it (`host`): a range not wholly in the window
//! is a decline. Guest values are read unaligned, little-endian, as the game stores them. Every store a kernel makes is
//! marked for the renderer's write watch (`mark`), as the lifted stores are.

/// The host pointer of the guest bytes `[a, a + n)`, `None` when any is outside the guest window or the range wraps.
pub(crate) fn host(a: u64, n: u64) -> Option<*mut u8> {
    host_sys::mem::range(a, n).map(core::ptr::NonNull::as_ptr)
}

/// A u16 at a host pointer.
///
/// # Safety
///
/// `p` is readable for 2 bytes.
pub(crate) unsafe fn ld16(p: *const u8) -> u32 {
    // SAFETY: the caller's.
    u32::from(unsafe { p.cast::<u16>().read_unaligned() })
}

/// A u32 at a host pointer.
///
/// # Safety
///
/// `p` is readable for 4 bytes.
pub(crate) unsafe fn ld32(p: *const u8) -> u32 {
    // SAFETY: the caller's.
    unsafe { p.cast::<u32>().read_unaligned() }
}

/// A u64 at a host pointer.
///
/// # Safety
///
/// `p` is readable for 8 bytes.
pub(crate) unsafe fn ld64(p: *const u8) -> u64 {
    // SAFETY: the caller's.
    unsafe { p.cast::<u64>().read_unaligned() }
}

/// Four u32 lanes at a host pointer.
///
/// # Safety
///
/// `p` is readable for 16 bytes.
pub(crate) unsafe fn ld128(p: *const u8) -> [u32; 4] {
    // SAFETY: the caller's.
    unsafe { core::array::from_fn(|i| ld32(p.add(4 * i))) }
}

/// Whether `[a, a + an)` and `[b, b + bn)` meet.
pub(crate) fn overlaps(a: u64, an: u64, b: u64, bn: u64) -> bool {
    a < b.wrapping_add(bn) && b < a.wrapping_add(an)
}

/// The guest range `[a, a + n)` marked written.
pub(crate) fn mark(a: u64, n: u64) {
    host_sys::mem::mark(a, n);
}

/// The lowest and the highest u16 at the offsets `at` of records `[from, n)` of `size` bytes from `rec` (`(0xffff, 0)`
/// for none).
///
/// # Safety
///
/// `rec` is readable for `n * size` bytes.
pub(crate) unsafe fn u16_span(rec: *const u8, from: u64, n: u64, size: u64, at: &[u64]) -> (u32, u32) {
    let (mut lo, mut hi) = (0xffff, 0);
    for i in from..n {
        for &o in at {
            // SAFETY: the caller's: inside record i.
            let v = unsafe { ld16(rec.add((i * size + o) as usize)) };
            lo = lo.min(v);
            hi = hi.max(v);
        }
    }
    (lo, hi)
}

/// The highest u16 at the offsets `at` of records `[0, n)` (0 for none).
///
/// # Safety
///
/// As [`u16_span`].
pub(crate) unsafe fn top_u16(rec: *const u8, n: u64, size: u64, at: &[u64]) -> u32 {
    // SAFETY: the caller's.
    unsafe { u16_span(rec, 0, n, size, at) }.1
}

/// The offsets of the 16 u16 indices of a collision batch.
pub(crate) const BATCH_AT: [u64; 16] = [0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30];

/// Records naming particle slots: `n` of `size` bytes from `p`, each slot a u16 at the offsets `at`.
pub(crate) struct Records<'a> {
    pub p: *const u8,
    pub n: u64,
    pub size: u64,
    pub at: &'a [u64],
}

impl Records<'_> {
    /// The highest slot they name (0 for none).
    ///
    /// # Safety
    ///
    /// `p` is readable for `n * size` bytes.
    pub unsafe fn top(&self) -> u32 {
        // SAFETY: the caller's.
        unsafe { top_u16(self.p, self.n, self.size, self.at) }
    }
}
