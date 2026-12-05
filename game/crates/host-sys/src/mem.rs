/// The class of guest memory `[addr, addr + len)` is wholly in (`region::*`), 0 when it is not wholly mapped.
#[must_use]
pub fn region(addr: u64, len: u64) -> i32 {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call.
        unsafe { crate::ffi::hos_mem_region(addr, len) }
    }
    #[cfg(feature = "fake")]
    {
        if crate::fake::range(addr, len).is_some() { region::HEAP } else { 0 }
    }
}

/// [`region`]'s classes.
pub mod region {
    /// The game's image.
    pub const IMAGE: i32 = 1;
    /// Longshot's own objects.
    pub const SYSTEM: i32 = 2;
    /// The heap.
    pub const HEAP: i32 = 3;
    /// An address region the game mapped.
    pub const REGION: i32 = 4;
}

use core::ptr::NonNull;

/// The host address of guest address 0, and the window's end, as the host gave them (0: not asked yet).
#[cfg(not(feature = "fake"))]
static WINDOW_BASE: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
#[cfg(not(feature = "fake"))]
static WINDOW_END: core::sync::atomic::AtomicU64 = core::sync::atomic::AtomicU64::new(0);

/// The guest window's host base and end, asked of the host the first time (any thread; a race asks twice and gets
/// the same values, which never change in a run).
#[cfg(not(feature = "fake"))]
#[inline]
fn window() -> (usize, u64) {
    use core::sync::atomic::Ordering::{Acquire, Relaxed};
    // (acquire: the end is stored after the base with release, so an end seen means its base is seen; on x86 a plain load)
    let end = WINDOW_END.load(Acquire);
    if end != 0 {
        return (WINDOW_BASE.load(Relaxed), end);
    }
    window_slow()
}

#[cfg(not(feature = "fake"))]
#[cold]
fn window_slow() -> (usize, u64) {
    use core::sync::atomic::Ordering::{Relaxed, Release};
    // SAFETY: value calls. Guest address 0 is in the window (its end is past it), so its host address is the base:
    // hos.h's GP(0), whatever base the build has (a constant, or 0 on the web).
    let (end, base) = unsafe { (crate::ffi::hos_guest_end(), crate::ffi::hos_guest_bytes(0, 1) as usize) };
    // (the base first, the end after it with release: a reader that sees the end sees its base. Every thread that
    // races here stores the same two values)
    WINDOW_BASE.store(base, Relaxed);
    WINDOW_END.store(end, Release);
    (base, end)
}

/// The host pointer of the `len` bytes at guest `addr` in a window of host base `base` ending at guest address `end`:
/// `None` unless all of them are inside it (`hos_guest_range`'s test, host/hos.h).
#[inline]
#[must_use]
pub fn window_ptr(base: usize, end: u64, addr: u64, len: u64) -> Option<*mut u8> {
    (addr < end && len <= end - addr).then(|| base.wrapping_add(addr as usize) as *mut u8)
}

/// A host pointer to the `len` guest bytes at `addr`, or `None` when any of them is outside the guest window
/// (or the range wraps). The window's address stays fixed for the run. On Windows its pages may be
/// reserved or decommitted. A direct load can commit them on first touch.
///
/// Inline, with no call into the host: the window's base and end are asked of the host once (both are fixed for the
/// run) and the check is `hos_guest_range`'s (host/hos.h), so a guest read or write from Rust costs what the C's did.
#[must_use]
#[inline]
pub fn range(addr: u64, len: u64) -> Option<NonNull<u8>> {
    #[cfg(not(feature = "fake"))]
    {
        let (base, end) = window();
        NonNull::new(window_ptr(base, end, addr, len)?)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::range(addr, len)
    }
}

/// Host address corresponding to guest zero for a flat window of at least `end` bytes.
/// Every kernel access must separately validate its complete 64-bit range against the guest window.
/// The pointer does not guarantee physical backing for each page. Callers check outputs against the
/// image and mark guest writes. With the fake host, only explicitly mapped ranges have backing.
#[must_use]
pub fn kernel_window(end: u64) -> Option<NonNull<u8>> {
    #[cfg(not(feature = "fake"))]
    {
        range(0, end)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::window_base(end)
    }
}

/// The guest bytes at `addr` copied into `out` without ever faulting: `false` when any of them is outside the guest
/// window or, on Windows, on a page with no memory behind it now (the heap is committed as the game touches it, and
/// pages it gives back are decommitted: a plain read would fault and commit the page). For reads of memory the game
/// may have let go of (the mod API's `memory.read`); `out` is left as it was or part filled when `false`.
#[must_use]
pub fn copy_out(addr: u64, out: &mut [u8]) -> bool {
    if out.is_empty() {
        return true;
    }
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: out is writable for its length; the host checks the guest range and copies through the kernel
        // on Windows, so no page fault is taken.
        unsafe { crate::ffi::hos_mem_copy_out(addr, out.as_mut_ptr().cast(), out.len() as u64) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        let Some(p) = crate::fake::range(addr, out.len() as u64) else { return false };
        // SAFETY: the stand-in's range is one of this thread's buffers, out.len() bytes long from p.
        unsafe { core::ptr::copy_nonoverlapping(p.as_ptr(), out.as_mut_ptr(), out.len()) };
        true
    }
}

/// The guest bytes at `addr` copied into `out`, for a span on pages the replaced routine reads on that call (it may
/// include bytes the routine skips; a page it may not read takes [`copy_out`]): `false`, nothing copied, when the
/// start is below guest 0x100000, or any byte is outside the window (an empty read checks its start the same).
/// Otherwise it copies and returns `true`: on Windows a reserved or decommitted page is committed on touch and reads as
/// zeros, as it does for the lifted load; Linux maps the whole window readable. A concurrent decommit races the copy as
/// it races the lifted load.
///
/// It is a byte copy (`memcpy`): no width is read in one load, so a value another thread stores meanwhile can be torn,
/// where the lifted routine's aligned load would not be; and it orders nothing against other threads. Use it for data
/// no other thread writes while the routine runs. For check-mode snapshots and speculative probes, use [`copy_out`].
///
/// The stand-in host declines a range with bytes that nothing maps, unless the test asks for the host's zeros
/// (`fake::set_unmapped_reads_zero`).
#[inline]
#[must_use]
pub fn hook_read(addr: u64, out: &mut [u8]) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: out is writable for its length. The host validates the complete guest range.
        unsafe { crate::ffi::hos_hook_read(addr, out.as_mut_ptr().cast(), out.len() as u64) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        if addr < 0x10_0000 || window_ptr(0, 1 << 39, addr, out.len() as u64).is_none() {
            return false;
        }
        if copy_out(addr, out) {
            return true;
        }
        if !crate::fake::unmapped_reads_zero() {
            return false;
        }
        // (the host's: a byte mapped as it is, the rest as a page committed on touch; inside the window, checked above)
        for (i, b) in out.iter_mut().enumerate() {
            *b = crate::fake::range(addr + i as u64, 1).map_or(0, |p| {
                // SAFETY: the stand-in's range is one mapped byte of this thread's buffers.
                unsafe { p.as_ptr().read() }
            });
        }
        true
    }
}

/// `size` bytes of guest memory from the system region (`hos_sys_alloc`), aligned to `align`, zeroed and never
/// freed: its guest address, or `None` when the region is full. For what lives as long as the run and the game
/// reads (a table the lifted code follows, strings an event reads after its request returns).
#[must_use]
pub fn sys_alloc(size: u64, align: u64) -> Option<u64> {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call; the host takes its own lock.
        let a = unsafe { crate::ffi::hos_sys_alloc(size, align) };
        (a != 0).then_some(a)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::sys_alloc(size, align)
    }
}

/// Frees memory the host's C allocated and handed to the game side (a data rule's table the C published).
///
/// # Safety
///
/// `p` must be null or come from the host's allocator, and must not be used again.
pub unsafe fn free_host(p: *mut core::ffi::c_void) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: the caller's contract.
    unsafe {
        crate::ffi::hos_free(p);
    }
    #[cfg(feature = "fake")]
    let _ = p;
}

/// Marks the pages of a range the game side wrote, as the lifted code's stores do, so the renderer's write
/// watch and the control bridge's watches see it.
pub fn mark(addr: u64, len: u64) {
    #[cfg(not(feature = "fake"))]
    {
        // (the host's size is 32 bits: a longer range in parts, each page marked once)
        const PART: u64 = 1 << 30;
        let mut at = addr;
        let mut left = len;
        while left > 0 {
            let n = left.min(PART);
            // SAFETY: stores into the host's mark table, one a page, for any address.
            unsafe { crate::ffi::hos_guest_mark(at, n as core::ffi::c_uint) };
            at = at.wrapping_add(n);
            left -= n;
        }
    }
    #[cfg(feature = "fake")]
    crate::fake::mark(addr, len);
}

/// Sleeps while the aligned 32-bit guest word at `addr` holds `expected`, at most `ms` milliseconds (`None`: no
/// limit): `true` when woken or the word changed, `false` when the time ran out (or the system has no such wait, or
/// `addr` is no aligned word of the window). A wake may be spurious: read the word again.
pub fn wait32(addr: u64, expected: u32, ms: Option<u32>) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a value call; the host checks the address and only reads the word.
        unsafe { crate::ffi::hos_guest_wait32(addr, expected, ms.unwrap_or(u32::MAX)) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::wait32(addr, expected, ms)
    }
}

/// Wakes one thread sleeping in [`wait32`] on the guest word at `addr`, or every one (`all`).
pub fn wake32(addr: u64, all: bool) {
    #[cfg(not(feature = "fake"))]
    // SAFETY: a value call; the host checks the address and does not write the word.
    unsafe {
        crate::ffi::hos_guest_wake32(addr, i32::from(all));
    }
    #[cfg(feature = "fake")]
    crate::fake::wake32(addr, all);
}

#[cfg(test)]
mod tests {
    use super::window_ptr;

    #[test]
    fn the_inline_range_check_is_the_host_s() {
        let (base, end) = (0x1000_0000_0000usize, 0x80_0000_0000u64);
        assert_eq!(window_ptr(base, end, 0x8000_0000, 4), Some((base + 0x8000_0000) as *mut u8));
        assert_eq!(window_ptr(base, end, end - 4, 4), Some((base + end as usize - 4) as *mut u8), "its last bytes");
        assert_eq!(window_ptr(base, end, end - 4, 5), None, "past the end");
        assert_eq!(window_ptr(base, end, end, 0), None, "the end itself");
        assert_eq!(window_ptr(base, end, 8, u64::MAX), None, "a length that wraps");
        assert_eq!(window_ptr(base, end, u64::MAX, 1), None);
    }
}
